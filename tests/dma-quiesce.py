#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise actual quiesce, containment and shutdown helpers with ALSA/PCI stubs."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--tree", type=Path, default=Path(__file__).resolve().parents[1])
parser.add_argument("--case", choices=["busy", "shutdown", "all"], default="all")
args = parser.parse_args()
core = (args.tree / "creative_ae9_core.c").read_text()
pcm = (args.tree / "creative_ae9_pcm.c").read_text()


def function(src, name):
    start = re.search(r"^(?:static )?[^;{}\n]+?\b" + name + r"\([^;{]*\)\s*\{", src, re.M)
    assert start, name
    depth = 1
    for end in range(start.end(), len(src)):
        depth += (src[end] == "{") - (src[end] == "}")
        if depth == 0:
            return src[start.start():end+1]
    raise ValueError(name)


code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
typedef uint16_t u16;
#define U16_MAX UINT16_MAX
#define PCI_D0 0
#define PCI_COMMAND 4
#define PCI_COMMAND_MASTER 4
#define PCI_EXP_DEVSTA 0
#define PCI_EXP_DEVSTA_TRPND 32
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,x) ((v)=(x))
#define spin_lock_irqsave(l,f) ((void)(l),(f)=0)
#define spin_unlock_irqrestore(l,f) ((void)(l),(void)(f))
#define mutex_lock(l) ((void)(l))
#define mutex_unlock(l) ((void)(l))
static bool mutex_trylock(int *l) {return true;}
#define dev_err(...) ((void)0)
#define dev_crit(...) ((void)0)
#define dev_info(...) ((void)0)
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
#define SNDRV_PCM_STATE_OPEN 0
#define SNDRV_PCM_STATE_DISCONNECTED 1
struct list_head {bool empty;};
struct snd_card {int files_lock; struct list_head files_list; bool disconnected;};
struct snd_pcm_runtime {int state;};
struct snd_pcm_substream {struct snd_pcm_runtime *runtime; struct snd_pcm_substream *next;};
struct snd_pcm {int open_mutex; struct {struct snd_pcm_substream *substream;} streams[2];};
struct ae9_dma_owner {bool pinned;};
struct creative_chip;
struct device {struct creative_chip *chip; bool locked;};
struct pci_dev {struct device dev; bool master, stuck, bad, pending, disconnected, pcie; int irq,current_state;};
struct device_attribute {int dummy;};
struct work_struct {bool pending;};
struct creative_chip {
    struct pci_dev *pci; struct device *dev; struct snd_card *card;
    struct ae9_dma_owner *dma_owner;
    bool unloading,dma_fault,card_hung,suspended,detach_drained,dma_released;
    bool dma_recovery_closed,irq_on,zxr_irq_registered;
    int lock,corb_mutex;
    struct work_struct dead_work,resume_work;
    unsigned npcms; struct snd_pcm *pcms[1];
};
static int scheduled,prepare_calls,shutdown_actions,detach_calls,fence_calls,contain_writes,notifies,pcm_stops;
static bool stop_failed, prepare_ok, detach_ok, fence_ok;
static void schedule_work(struct work_struct *work) {scheduled++;work->pending=true;}
static void cancel_work_sync(struct work_struct *work) {work->pending=false;}
static bool list_empty(struct list_head *h) {return h->empty;}
static int kstrtobool(const char *s,bool *b) {*b=*s=='1';return 0;}
static bool device_trylock(struct device *d) {if(d->locked)return false;d->locked=true;return true;}
static void device_unlock(struct device *d) {assert(d->locked);d->locked=false;}
static struct creative_chip *dev_get_drvdata(struct device *d) {return d->chip;}
static struct creative_chip *pci_get_drvdata(struct pci_dev *p) {return p->dev.chip;}
static bool pci_dev_is_disconnected(struct pci_dev *p) {return p->disconnected;}
static bool pci_is_pcie(struct pci_dev *p) {return p->pcie;}
static int pci_read_config_word(struct pci_dev *p,int reg,u16 *v) {*v=p->bad?U16_MAX:p->master?PCI_COMMAND_MASTER:0;return p->bad?-EIO:0;}
static void pci_clear_master(struct pci_dev *p) {contain_writes++;if(!p->stuck&&!p->bad)p->master=false;}
static bool pci_wait_for_pending_transaction(struct pci_dev *p) {return !p->pending;}
static int pcie_capability_read_word(struct pci_dev *p,int reg,u16 *v) {*v=p->bad?U16_MAX:p->pending?PCI_EXP_DEVSTA_TRPND:0;return p->bad?-EIO:0;}
void creative_ae9_dma_fault(struct creative_chip *c);
static struct creative_chip *active;
static void snd_card_disconnect(struct snd_card *c) {
    if(c->disconnected)return;
    c->disconnected=true;
    /* ALSA attempts STOP and sets DISCONNECTED unconditionally. */
    if(stop_failed)creative_ae9_dma_fault(active);
}
static bool ae9_prepare_detach(struct creative_chip *c) {prepare_calls++;if(prepare_ok)c->detach_drained=c->dma_released=true;return prepare_ok;}
static void ae9_dma_owner_unpin(struct ae9_dma_owner *o) {o->pinned=false;}
static void creative_ae9_stop_works(struct creative_chip *c) {shutdown_actions++;}
static bool ae9_is_zxr(struct creative_chip *c) {return true;}
static void zxr_shutdown(struct creative_chip *c,const char *reason) {shutdown_actions++;}
static void creative_ae9_dsd_abort(struct creative_chip *c,const char *reason) {shutdown_actions++;}
static void ae9_irq_hands_off(struct creative_chip *c) {shutdown_actions++;c->suspended=true;}
static void creative_ae9_win_shutdown(struct creative_chip *c,const char *reason) {shutdown_actions++;}
static void ae9_debugfs_remove(struct creative_chip *c) {}
static void creative_ae9_fx_remove(struct creative_chip *c) {}
static void creative_ae9_corb_free(struct creative_chip *c) {}
static void synchronize_irq(int irq) {}
static bool ae9_dma_fence(struct creative_chip *c) {fence_calls++;return fence_ok;}
static bool ae9_dma_detach(struct creative_chip *c) {if(c->dma_released)return true;detach_calls++;if(detach_ok)c->dma_released=true;return detach_ok;}
static bool creative_ae9_dead(struct creative_chip *c) {return c->card_hung||c->dma_fault;}
static void creative_ae9_dma_quiesce(struct creative_chip *c) {pcm_stops++;}
static unsigned creative_ae9_dma_stop_all(struct creative_chip *c) {return 0;}
static void ae9_dma_reassert_override(struct pci_dev *p) {}
static void creative_ae9_dead_notify(struct creative_chip *c) {notifies++;}
static void creative_ae9_health_notify(struct creative_chip *c) {notifies++;}
static void snd_pcm_stream_lock_irq(struct snd_pcm_substream *s) {}
static void snd_pcm_stream_unlock_irq(struct snd_pcm_substream *s) {}
static int snd_pcm_stop(struct snd_pcm_substream *s,int state) {pcm_stops++;return 0;}
static ssize_t sysfs_emit(char *buf,const char *fmt,...) {va_list ap;va_start(ap,fmt);int n=vsprintf(buf,fmt,ap);va_end(ap);return n;}
'''
for src,name in [(core,"ae9_pci_master_off"),(core,"ae9_pci_pending_clear"),
                 (core,"creative_ae9_dma_contain"),(pcm,"creative_ae9_dma_fault"),
                 (pcm,"creative_ae9_dead_work"),(core,"creative_ae9_set_unloading"),
                 (core,"ae9_disconnect_card"),(core,"ae9_card_has_files"),
                 (core,"ae9_close_dma_recovery"),(core,"dma_quiesce_store"),
                 (core,"dma_state_show"),(core,"creative_ae9_shutdown")]:
    # The historical source has no new helpers. Run the same assertions
    # on that source without changing the historical production functions.
    if re.search(r"^(?:static )?[^;{}\n]+?\b"+name+r"\([^;{]*\)\s*\{", src, re.M):
        code += "\n"+function(src,name)+"\n"
if "static ssize_t dma_state_show(" in core:
    code += '\n#define HAVE_DMA_STATE\n'
code += r'''
static void reset_fixture(struct creative_chip *c,struct pci_dev *p,struct snd_card *card,struct ae9_dma_owner *o) {
    *p=(struct pci_dev){.master=true,.pcie=true};
    *card=(struct snd_card){.files_list={.empty=false}};
    *o=(struct ae9_dma_owner){.pinned=true};
    *c=(struct creative_chip){.pci=p,.dev=&p->dev,.card=card,.dma_owner=o};
    p->dev.chip=c;active=c;scheduled=prepare_calls=shutdown_actions=detach_calls=fence_calls=contain_writes=notifies=pcm_stops=0;
    stop_failed=prepare_ok=detach_ok=fence_ok=false;
}
int main(void) {
    struct snd_card card;
    struct ae9_dma_owner owner;
    struct pci_dev p;
    struct creative_chip c;
    if (RUN_BUSY) {
        reset_fixture(&c,&p,&card,&owner);
        stop_failed=true;
        assert(dma_quiesce_store(&p.dev,NULL,"1",1)==-EBUSY);
        assert(c.dma_fault && c.unloading && scheduled==1 && !p.master && !prepare_calls && owner.pinned &&
               "failed STOP with open ALSA file must attempt hardware containment");
        /* Worker may run after the card is no longer available. */
        c.card=NULL;c.npcms=1;c.pcms[0]=NULL;
        creative_ae9_dead_work(&c.dead_work);
        assert(!notifies && !pcm_stops && !p.master);
        c.card=&card;c.npcms=0;
        p.master=true;p.stuck=true;
        assert(dma_quiesce_store(&p.dev,NULL,"1",1)==-EIO && p.master && owner.pinned);
        p.stuck=false;p.pending=true;
        assert(dma_quiesce_store(&p.dev,NULL,"1",1)==-EIO && !p.master && owner.pinned);
        p.pending=false;
        assert(dma_quiesce_store(&p.dev,NULL,"1",1)==-EBUSY && !p.master && owner.pinned);
        card.files_list.empty=true;prepare_ok=true;
        assert(dma_quiesce_store(&p.dev,NULL,"1",1)==1 && !owner.pinned && c.dma_released);
#ifdef HAVE_DMA_STATE
        char state[32];
        assert(dma_state_show(&p.dev,NULL,state)>0 && !strcmp(state,"quiesced\n"));
        c.card=NULL;c.dma_released=false;c.detach_drained=true;
        assert(dma_state_show(&p.dev,NULL,state)>0 && !strcmp(state,"retained\n"));
#endif
        puts("PASS: failed STOP, busy files, hardware-only worker, unconfirmed BM/pending, retry, release and state.");
    }
    if (RUN_SHUTDOWN) {
        reset_fixture(&c,&p,&card,&owner);
        c.detach_drained=true;c.dma_released=false;c.suspended=true;
        creative_ae9_shutdown(&p);
        assert(detach_calls==1 && !c.dma_released && owner.pinned && "drained but unfenced shutdown must retry");
        detach_ok=true;creative_ae9_shutdown(&p);
        assert(detach_calls==2 && c.dma_released && owner.pinned);
        creative_ae9_shutdown(&p);assert(detach_calls==2);
        reset_fixture(&c,&p,&card,&owner);
        stop_failed=true;
        creative_ae9_shutdown(&p);
        assert(!p.master && !detach_calls && !fence_calls && owner.pinned && !c.dma_released);
        reset_fixture(&c,&p,&card,&owner);
        card.files_list.empty=true;fence_ok=true;
        creative_ae9_shutdown(&p);
        assert(fence_calls==1 && c.dma_recovery_closed && !c.dead_work.pending && !c.dma_released && owner.pinned);
        creative_ae9_dma_fault(&c);assert(!c.dead_work.pending);
        puts("PASS: drained fence retry, shutdown with open files, no release without detach, final work gate.");
    }
}
'''
code=code.replace('RUN_BUSY','1' if args.case in ('all','busy') else '0').replace('RUN_SHUTDOWN','1' if args.case in ('all','shutdown') else '0')
with tempfile.TemporaryDirectory(prefix=".dma-quiesce-test-",dir=args.tree) as tmp:
    cfile=Path(tmp)/"test.c";exe=Path(tmp)/"test"
    cfile.write_text(code)
    subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Wno-unused-parameter","-Wno-unused-function",str(cfile),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
