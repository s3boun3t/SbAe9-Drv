#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the actual owner, fence and quarantine helpers against PCI/DMA stubs."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--tree", type=Path, default=Path(__file__).resolve().parents[1])
parser.add_argument("--revision", help="Extract the historical terminal path from this commit")
args = parser.parse_args()


def read(name):
    if args.revision:
        return subprocess.check_output(
            ["git", "--no-optional-locks", "-C", str(args.tree), "show",
             args.revision + ":" + name], text=True)
    return (args.tree / name).read_text()


def function(src, name):
    match = re.search(r"^(?:static )?[^;{}\n]+?\b" + name + r"\([^;{]*\)\s*\{", src, re.M)
    assert match, name
    depth = 1
    for end in range(match.end(), len(src)):
        depth += (src[end] == "{") - (src[end] == "}")
        if depth == 0:
            return src[match.start():end + 1]
    raise ValueError(name)


core = read("creative_ae9_core.c")
pcm = read("creative_ae9_pcm.c")
dsp = read("creative_ae9_dsp.c")
header = read("creative_ae9.h")

stub = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stddef.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t dma_addr_t;
#define U16_MAX UINT16_MAX
#define U32_MAX UINT32_MAX
#define GFP_KERNEL 0
#define CONFIG_X86 1
#define IS_ENABLED(x) (x)
#define AE9_HAVE_DEVICE_DRIVER_OVERRIDE
#define CREATIVE_AE9_DRV_NAME "test-driver"
#define THIS_MODULE NULL
#define PCI_COMMAND 4
#define PCI_COMMAND_MASTER 4
#define PCI_EXP_DEVSTA 0
#define PCI_EXP_DEVSTA_TRPND 0x20
#define PCI_D0 0
#define AZX_REG_GCTL 0
#define AZX_GCTL_RESET 1
#define BUS_NOTIFY_ADD_DEVICE 1
#define BUS_NOTIFY_DEL_DEVICE 2
#define NOTIFY_DONE 0
#define READ_ONCE(v) (v)
#define ARRAY_SIZE(v) (sizeof(v)/sizeof((v)[0]))
#define dev_err(...) ((void)0)
#define dev_crit(...) ((void)0)
#define mutex_lock(p) ((void)(p))
#define mutex_unlock(p) ((void)(p))
#define udelay(x) ((void)(x))
#define DEFINE_MUTEX(n) int n
struct list_head {struct list_head *next,*prev;};
#define LIST_HEAD(n) struct list_head n={&n,&n}
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
#define list_for_each_entry(p,h,m)     for (p=container_of((h)->next,__typeof__(*p),m); &p->m!=(h);          p=container_of(p->m.next,__typeof__(*p),m))
static void INIT_LIST_HEAD(struct list_head *h) {h->next=h->prev=h;}
static void list_add_tail(struct list_head *n,struct list_head *h) {
    n->prev=h->prev; n->next=h; h->prev->next=n; h->prev=n;
}
static void list_del_init(struct list_head *n) {
    n->prev->next=n->next; n->next->prev=n->prev; INIT_LIST_HEAD(n);
}
struct device_driver {const char *name;};
struct pci_driver {struct device_driver driver;};
struct pci_bus {int domain; unsigned number;};
struct device {
    bool translated, coherent, alloc_pool, ops;
    void *dma_range_map;
    const char *override;
    void (*action)(void *);
    void *action_arg;
};
struct pci_dev {
    struct device dev;
    struct pci_bus *bus;
    u8 devfn;
    int refs,current_state;
    bool disconnected,pcie,master,master_stuck,config_bad,pending,reset_ok,alone;
};
struct snd_dma_buffer {void *area; size_t bytes;};
struct notifier_block {int unused;};
static int module_refs, free_count, owner_frees, reset_calls, config_writes;
static bool mmio_bad, hda_stuck, fence_proven, allow_free;
static u32 gctl;
static unsigned char freed[256];
static bool pci_dev_is_disconnected(struct pci_dev *p) {return p->disconnected;}
static bool pci_is_pcie(struct pci_dev *p) {return p->pcie;}
static int pci_read_config_word(struct pci_dev *p,int reg,u16 *v) {
    *v=p->config_bad?U16_MAX:p->master?PCI_COMMAND_MASTER:0;
    return p->config_bad?-EIO:0;
}
static void pci_clear_master(struct pci_dev *p) {
    config_writes++; assert(!p->config_bad);
    if (!p->master_stuck) p->master=false;
}
static int pci_wait_for_pending_transaction(struct pci_dev *p) {return !p->pending;}
static int pcie_capability_read_word(struct pci_dev *p,int reg,u16 *v) {
    *v=p->config_bad?U16_MAX:p->pending?PCI_EXP_DEVSTA_TRPND:0;
    return p->config_bad?-EIO:0;
}
static bool creative_ae9_alone_on_bus(struct pci_dev *p) {return p->alone;}
static int pci_reset_function_locked(struct pci_dev *p) {
    reset_calls++;
    if (!p->reset_ok) return -EIO;
    fence_proven=true; gctl=0;
    return 0;
}
static u32 readl(void *p) {return mmio_bad?U32_MAX:gctl;}
static void writel(u32 v,void *p) {
    assert(!mmio_bad);
    if (!hda_stuck) {gctl=v; if (!(v&1)) fence_proven=true;}
}
static bool device_iommu_mapped(struct device *d) {return d->translated;}
static bool get_dma_ops(struct device *d) {return d->ops;}
static bool dev_is_dma_coherent(struct device *d) {return d->coherent;}
static bool is_swiotlb_for_alloc(struct device *d) {return d->alloc_pool;}
static bool try_module_get(void *m) {module_refs++; return true;}
static void module_put(void *m) {assert(module_refs>0); module_refs--;}
static struct pci_dev *pci_dev_get(struct pci_dev *p) {p->refs++;return p;}
static void pci_dev_put(struct pci_dev *p) {assert(p->refs>0);p->refs--;}
static int pci_domain_nr(struct pci_bus *b) {return b->domain;}
static int device_match_driver_override(struct device *d,const struct device_driver *drv) {
    return d->override?!strcmp(d->override,drv->name):-1;
}
static int device_set_driver_override(struct device *d,const char *s) {d->override=s;return 0;}
static int devm_add_action_or_reset(struct device *d,void(*action)(void*),void *arg) {
    d->action=action;d->action_arg=arg;return 0;
}
static void *kzalloc(size_t n,int flags) {return calloc(1,n);}
static void kfree(void *p) {owner_frees++;free(p);}
static struct pci_dev *to_pci_dev(void *d) {return container_of((struct device*)d,struct pci_dev,dev);}
static void check_free(void *p) {
    unsigned n=(uintptr_t)p;
    assert(n>0 && n<sizeof(freed) && !freed[n]);
    assert(fence_proven || allow_free);
    freed[n]=1;free_count++;
}
static void dma_free_coherent(struct device *d,size_t size,void *p,dma_addr_t addr) {
    assert(size);check_free(p);
}
static void snd_dma_free_pages(struct snd_dma_buffer *b) {check_free(b->area);}
'''
types = re.search(r"struct ae9_retained_dma \{.*?\n\};", header, re.S).group()
types += "\n" + re.search(r"struct ae9_retained_transfer \{.*?\n\};", header, re.S).group()
if args.revision:
    # Old code retained only pointers embedded in devres-owned chip.
    old_stub = r'''
struct creative_chip {
    struct pci_dev *pci; void *hda_regs;
    bool dma_fault,rings_stopped;
    struct ae9_retained_dma retained[30];
};
static void creative_ae9_release_retained_dma(struct creative_chip *c) {
    assert(fence_proven); c->retained[0].bdl=NULL;
}
static void creative_ae9_corb_release(struct creative_chip *c) {}
'''
    old_main = r'''
int main(void) {
    struct pci_dev p={.config_bad=true,.current_state=3};
    struct creative_chip *c=calloc(1,sizeof(*c));
    c->pci=&p;c->dma_fault=true;c->retained[0].bdl=(void*)1;
    /* The historical clear-master helper writes on an all-ones config read.
     * Here make config readable but leave BM stuck: no reset proof. */
    p.config_bad=false;p.master=true;p.master_stuck=true;
    ae9_dma_detach(c);
    assert(c->retained[0].bdl);
    free(c); /* devres final release */
    assert(p.refs>0 && module_refs>0 && "retained allocations have no owner after detach");
}
'''
    code = stub + types + old_stub + function(core, "ae9_dma_detach") + old_main
else:
    types += "\n" + re.search(r"struct ae9_dma_owner \{.*?\n\};",header,re.S).group()
    chip = r'''
struct creative_chip {
    struct pci_dev *pci; struct device *dev; void *hda_regs;
    struct ae9_dma_owner *dma_owner;
    bool suspend_dma_stopped,dma_released,rings_stopped;
};
static DEFINE_MUTEX(ae9_dma_quarantine_lock);
static LIST_HEAD(ae9_dma_quarantine);
static struct pci_driver creative_ae9_driver={{CREATIVE_AE9_DRV_NAME}};
static void creative_ae9_corb_release(struct creative_chip *c);
'''
    names = ["ae9_pci_master_off","ae9_pci_pending_clear","ae9_pci_reset_fence",
             "ae9_direct_dma_context","ae9_dma_override_match","ae9_dma_override_new_device",
             "ae9_dma_owner_unpin","ae9_dma_owner_drop","ae9_dma_owner_init",
             "ae9_dma_quarantine_probe","ae9_dma_pci_notify","ae9_dma_fence",
             "ae9_dma_detach","ae9_dma_park_owner"]
    if "static void ae9_dma_reassert_override(" in core:
        names.insert(names.index("ae9_dma_owner_unpin"), "ae9_dma_reassert_override")
    actual = function(dsp, "creative_ae9_release_transfer") + "\n"
    actual += function(pcm, "ae9_release_pcm_and_transfers") + "\n"
    actual += function(pcm, "creative_ae9_release_dma_owner") + "\n"
    actual += r'''
static void creative_ae9_corb_release(struct creative_chip *c) {
    creative_ae9_release_transfer(c->dev,&c->dma_owner->rings);
}
'''
    actual += "\n".join(function(core,n) for n in names)
    main = r'''
static void populate(struct ae9_dma_owner *o,unsigned base) {
    o->retained[0].audio=(struct snd_dma_buffer){(void*)(uintptr_t)(base+1),4096};
    o->retained[0].bdl=(void*)(uintptr_t)(base+2);
    o->retained[0].size=4096;
    o->retained_transfer[4]=(struct ae9_retained_transfer){
        .buf=(void*)(uintptr_t)(base+3),.bdl=(void*)(uintptr_t)(base+4),
        .buf_size=4096,.bdl_size=4096};
    o->rings=(struct ae9_retained_transfer){
        .buf=(void*)(uintptr_t)(base+5),.bdl=(void*)(uintptr_t)(base+6),
        .buf_size=4096,.bdl_size=4096};
    o->position=(struct ae9_retained_transfer){.buf=(void*)(uintptr_t)(base+7),.buf_size=4096};
}
static struct pci_dev device(struct pci_bus *b,bool translated) {
    return (struct pci_dev){.dev={.translated=translated,.coherent=true},
                           .bus=b,.alone=true,.master=true,.pcie=true};
}
static void devres_release(struct pci_dev *p) {
    p->dev.action(p->dev.action_arg);p->dev.action=NULL;p->dev.action_arg=NULL;
}
static void simulate_fault(void) {
    mmio_bad=true;hda_stuck=true;fence_proven=false;gctl=1;
}
int main(void) {
    struct pci_bus bus={0,6};
    struct pci_dev p=device(&bus,false);
    struct creative_chip c={.pci=&p,.dev=&p.dev};
    assert(!ae9_dma_owner_init(&c));assert(module_refs==1 && p.refs==1);
    populate(c.dma_owner,0);
    simulate_fault();p.config_bad=true;
    int writes=config_writes;
    assert(!ae9_dma_detach(&c));assert(!free_count && config_writes==writes);
    assert(!ae9_dma_detach(&c));assert(module_refs==1);
    /* Unavoidable unbind retains the independent owner across devres cleanup. */
    ae9_dma_park_owner(&c);devres_release(&p);
    assert(module_refs==1 && p.refs==1 && !owner_frees && !free_count);
    assert(ae9_dma_quarantine_probe(&p)==-EBUSY);
    struct pci_dev replacement=device(&bus,false);
    assert(ae9_dma_quarantine_probe(&replacement)==-EBUSY);
    ae9_dma_pci_notify(NULL,BUS_NOTIFY_ADD_DEVICE,&replacement.dev);
    assert(replacement.dev.override && !strcmp(replacement.dev.override,CREATIVE_AE9_DRV_NAME));
    /* Reprobe same direct-context function after reset becomes possible. */
    p.config_bad=false;p.reset_ok=true;
    assert(!ae9_dma_quarantine_probe(&p));
    assert(free_count==7 && owner_frees==1 && !p.refs && !module_refs);
    assert(!ae9_dma_quarantine_probe(&p) && free_count==7);
    /* Normal controlled detach works just as well with translated DMA:
     * stay bound across repeated failures, release while context is valid. */
    p=device(&bus,true);c=(struct creative_chip){.pci=&p,.dev=&p.dev};
    assert(!ae9_dma_owner_init(&c));populate(c.dma_owner,10);
    simulate_fault();p.pending=true;
    assert(!ae9_dma_detach(&c));assert(!ae9_dma_detach(&c));
    assert(free_count==7 && module_refs==1);
    p.pending=false;mmio_bad=false;hda_stuck=false;
    assert(ae9_dma_detach(&c));assert(ae9_dma_detach(&c));
    assert(free_count==14 && c.dma_released);
    ae9_dma_owner_unpin(c.dma_owner);devres_release(&p);
    assert(!module_refs && !p.refs && owner_frees==2 && free_count==14);
    /* D3 without earlier proof must not release; true disconnect while
     * bound retains the DMA API context and supplies proof. */
    p=device(&bus,true);c=(struct creative_chip){.pci=&p,.dev=&p.dev};
    assert(!ae9_dma_owner_init(&c));populate(c.dma_owner,20);
    simulate_fault();p.current_state=3;p.config_bad=true;
    assert(!ae9_dma_detach(&c) && free_count==14);
    p.disconnected=true;fence_proven=true;
    assert(ae9_dma_detach(&c) && free_count==21);
    devres_release(&p);assert(!module_refs);
    /* Direct physical disconnect after an unexpected detach. */
    p=device(&bus,false);c=(struct creative_chip){.pci=&p,.dev=&p.dev};
    assert(!ae9_dma_owner_init(&c));populate(c.dma_owner,30);
    simulate_fault();p.config_bad=true;
    assert(!ae9_dma_detach(&c));ae9_dma_park_owner(&c);devres_release(&p);
    p.disconnected=true;fence_proven=true;
    ae9_dma_pci_notify(NULL,BUS_NOTIFY_DEL_DEVICE,&p.dev);
    assert(free_count==28 && !module_refs && !p.refs);
    /* A translated owner cannot be freed using a stale DMA context.
     * Even a later physical disconnect must not call dma_free. */
    p=device(&bus,true);c=(struct creative_chip){.pci=&p,.dev=&p.dev};
    p.dev.override=CREATIVE_AE9_DRV_NAME;
    assert(!ae9_dma_owner_init(&c));populate(c.dma_owner,40);
    /* A lost pre-probe override must be restored by a failed remove. */
    p.dev.override=NULL;
    simulate_fault();p.config_bad=true;
    assert(!ae9_dma_detach(&c));ae9_dma_park_owner(&c);devres_release(&p);
    struct device_driver other={.name="other-driver"};
    assert(device_match_driver_override(&p.dev,&other)==0 &&
           "failed detach must keep other drivers excluded");
    p.config_bad=false;p.reset_ok=true;
    assert(ae9_dma_quarantine_probe(&p)==-EBUSY && free_count==28);
    p.disconnected=true;fence_proven=true;
    ae9_dma_pci_notify(NULL,BUS_NOTIFY_DEL_DEVICE,&p.dev);
    assert(free_count==28 && module_refs==1 && p.refs==1);
    puts("Owner survives devres; repeat failures, direct rebind/disconnect, D3, bound IOMMU recovery, unsafe IOMMU detach retained: PASS");
}
'''
    code = stub + types + chip + actual + main

with tempfile.TemporaryDirectory(prefix=".dma-owner-test-", dir=args.tree) as tmp:
    cfile = Path(tmp) / "owner.c"
    executable = Path(tmp) / "owner"
    cfile.write_text(code)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter",
                    "-Wno-unused-function", str(cfile), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
