#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Test the production handover script using fake sysfs and modprobe."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--script", type=Path,
                    default=Path(__file__).resolve().parents[1] /
                    "scripts/zxr-early-probe.sh")
args = parser.parse_args()
source = args.script.read_text()
driver_name = "snd-hda-codec-creative-ae9"
bdf = "0000:06:00.0"
stub_source = """#!/bin/sh
test "$(cat "$FIXTURE_DEVICE/driver_override")" = snd-hda-codec-creative-ae9 || exit 3
case "$FIXTURE_SCENARIO" in
    failed-probe) exit 1 ;;
    quarantined-unbound) touch "$FIXTURE_DEVICE/retained"; exit 0 ;;
esac
ln -s "$FIXTURE_DRIVER" "$FIXTURE_DEVICE/driver"
case "$FIXTURE_SCENARIO" in
    parked-bound) echo retained > "$FIXTURE_DEVICE/dma_state" ;;
    fault-bound) echo fault > "$FIXTURE_DEVICE/dma_state" ;;
    healthy-bound) echo active > "$FIXTURE_DEVICE/dma_state" ;;
esac
exit 0
"""
bound_states = {
    "healthy-bound": "active",
    "parked-bound": "retained",
    "fault-bound": "fault",
    "unknown-bound": "unknown",
}
scenarios = (*bound_states, "quarantined-unbound", "failed-probe",
             "already-overridden")

for mode in ("addon", "udev"):
    for scenario in scenarios:
        with tempfile.TemporaryDirectory(prefix="handover-") as tmp:
            root = Path(tmp)
            fake = root / "sys/bus/pci/devices" / bdf
            fake.mkdir(parents=True)
            driver = root / "sys/bus/pci/drivers" / driver_name
            driver.mkdir(parents=True)
            (root / "sys/module").mkdir(parents=True)
            for name, value in {
                "vendor": "0x1102", "device": "0x0012",
                "subsystem_vendor": "0x1102", "subsystem_device": "0x0010",
                "driver_override": "(null)",
            }.items():
                (fake / name).write_text(value + "\n")
            option = ("zxr_acm" if mode == "addon" else
                      "snd_hda_codec_creative_ae9.zxr")
            (root / "cmdline").write_text(f"{option}={bdf}\n")
            (root / "sys/bus/pci/drivers_probe").touch()
            if scenario == "already-overridden":
                (fake / "driver_override").write_text(driver_name + "\n")
            (root / "kmsg").touch()
            stub = root / "modprobe"
            stub.write_text(stub_source)
            stub.chmod(0o700)

            # Relocate all system paths used in both handover modes.
            copy = source.replace("/proc/cmdline", str(root / "cmdline"))
            copy = copy.replace("/dev/kmsg", str(root / "kmsg"))
            copy = copy.replace("/sys/", str(root / "sys") + "/")
            copy = copy.replace("/sbin/modprobe", str(stub))
            copy = copy.replace("modprobe -C /zxr-acm/options.conf -d /zxr-acm",
                                str(stub) + " -C fake -d fake")
            script = root / "probe.sh"
            script.write_text(copy)
            env = dict(os.environ, FIXTURE_DEVICE=str(fake),
                       FIXTURE_DRIVER=str(driver), FIXTURE_SCENARIO=scenario)
            command = ["/bin/sh", str(script)]
            if mode == "udev":
                command.append(bdf)
            result = subprocess.run(command, env=env, text=True,
                                    capture_output=True)
            override = (fake / "driver_override").read_text().strip()
            bound = (fake / "driver").is_symlink()
            log = (root / "kmsg").read_text()
            print(mode, scenario, result.returncode, bound, repr(override))
            print(log, result.stdout, result.stderr, end="")
            assert result.returncode == 0
            assert override == driver_name, "ownership guard must persist"
            assert not (root / "sys/bus/pci/drivers_probe").read_text(), (
                "no native fallback reprobe")
            if scenario == "healthy-bound":
                assert bound and "driver active" in log
            elif scenario in bound_states:
                assert bound and f"DMA state: {bound_states[scenario]}" in log
            else:
                assert not bound
                if scenario == "already-overridden":
                    assert "already has a driver override" in log
                else:
                    assert "probe failed" in log
            print("PASS")
print("PASS: early probe and udev preserve ownership on every attempted handover.")
