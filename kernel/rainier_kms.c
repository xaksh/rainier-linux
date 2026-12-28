// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_kms - DRM/KMS on top of the scanout that rainier_fb runs.
 *
 * rainier_fb takes over BB10's running picture (MDP4 RGB1 -> mixer 0 -> DMA_P
 * -> DSI1 video mode, 720x720, 60 Hz) and owns the panel, its supply and the
 * DSI link.  This driver leaves all of that alone.  It only
 *
 *   - points RGB1 at another buffer (address, stride, flush) for a page flip,
 *   - takes the MDP interrupt for the primary vsync, which rainier_fb does not
 *     request in video mode,
 *   - passes display off/on to rainier_fb's fb_blank.
 *
 * With it, buffers drawn by the Adreno 225 (msm.ko, separate_gpu_kms=1) reach
 * the panel without a copy.  Without a DRM client the panel shows /dev/fb0.
 *
 * fb0/blank may switch the panel off behind this driver's back (the power
 * key does).  The vsync interrupt then stops, so a flip that got no vsync
 * after 100 ms is completed by a timer.
 */
#define pr_fmt(fmt) "rainier-kms: " fmt

#include <linux/console.h>
#include <linux/dma-mapping.h>
#include <linux/fb.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/suspend.h>
#include <linux/timer.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

#define MDP_PHYS		0x05100000
#define MDP_SIZE		0x000F0000

#define MDP_INTR_ENABLE		0x00050
#define MDP_INTR_STATUS		0x00054
#define MDP_INTR_CLEAR		0x00058
#define MDP_INT_PRIM_VSYNC	BIT(7)
#define MDP_REG_FLUSH		0x18000	/* b0 mixer 0, b4 RGB1 */
#define MDP_FLUSH_RGB1		(BIT(4) | BIT(0))
#define MDP_RGB1_SRCP0_ADDR	0x40010
#define MDP_RGB1_SRC_YSTRIDE	0x40040
#define MDP_DSI_VIDEO_EN	0xE0000

#define FLIP_TIMEOUT_MS		100

struct rainier_kms {
	struct drm_device drm;
	struct drm_simple_display_pipe pipe;
	struct drm_connector conn;
	void __iomem *mdp;
	struct fb_info *fbi;		/* rainier_fb's fb0 */
	struct device *fbdev;
	struct timer_list flip_timer;
	struct drm_pending_vblank_event *flip;	/* drm.event_lock */
	bool blanked;			/* by a DRM client, not by fb0/blank */
	unsigned int n_vsync, n_flip, n_late;
};

#define to_kms(d) container_of(d, struct rainier_kms, drm)

static const struct drm_display_mode rainier_mode = {
	.clock = 34560, .type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	.hdisplay = 720, .hsync_start = 740, .hsync_end = 760, .htotal = 768,
	.vdisplay = 720, .vsync_start = 730, .vsync_end = 740, .vtotal = 750,
	.width_mm = 56, .height_mm = 56,
	.name = "720x720",
};

static void kms_scanout(struct rainier_kms *k, u32 addr, u32 stride)
{
	writel_relaxed(addr, k->mdp + MDP_RGB1_SRCP0_ADDR);
	writel_relaxed(stride, k->mdp + MDP_RGB1_SRC_YSTRIDE);
	wmb();
	writel(MDP_FLUSH_RGB1, k->mdp + MDP_REG_FLUSH);
}

static void kms_show_fb0(struct rainier_kms *k)
{
	kms_scanout(k, k->fbi->fix.smem_start, k->fbi->fix.line_length);
}

/* Completes the pending flip, if any.  From the interrupt, timer or disable. */
static bool kms_finish_flip(struct rainier_kms *k)
{
	struct drm_crtc *crtc = &k->pipe.crtc;
	unsigned long flags;
	bool had;

	spin_lock_irqsave(&k->drm.event_lock, flags);
	had = k->flip;
	if (had) {
		drm_crtc_send_vblank_event(crtc, k->flip);
		k->flip = NULL;
	}
	spin_unlock_irqrestore(&k->drm.event_lock, flags);
	if (had)
		drm_crtc_vblank_put(crtc);
	return had;
}

static void kms_flip_timeout(struct timer_list *t)
{
	struct rainier_kms *k = timer_container_of(k, t, flip_timer);

	if (kms_finish_flip(k))
		k->n_late++;
}

static irqreturn_t kms_irq(int irq, void *data)
{
	struct rainier_kms *k = data;
	u32 st = readl_relaxed(k->mdp + MDP_INTR_STATUS);

	if (!(st & MDP_INT_PRIM_VSYNC))
		return IRQ_NONE;
	writel(st, k->mdp + MDP_INTR_CLEAR);
	k->n_vsync++;
	drm_crtc_handle_vblank(&k->pipe.crtc);
	kms_finish_flip(k);
	return IRQ_HANDLED;
}

static void kms_fb_blank(struct rainier_kms *k, int blank)
{
	console_lock();
	mutex_lock(&k->fbi->lock);
	if (fb_blank(k->fbi, blank))
		drm_warn(&k->drm, "fb_blank(%d) failed\n", blank);
	mutex_unlock(&k->fbi->lock);
	console_unlock();
}

static void kms_enable(struct drm_simple_display_pipe *pipe,
		       struct drm_crtc_state *crtc_state,
		       struct drm_plane_state *plane_state)
{
	struct rainier_kms *k = to_kms(pipe->crtc.dev);

	if (k->blanked) {
		kms_fb_blank(k, FB_BLANK_UNBLANK);
		k->blanked = false;
	}
	drm_crtc_vblank_on(&pipe->crtc);
}

static void kms_disable(struct drm_simple_display_pipe *pipe)
{
	struct rainier_kms *k = to_kms(pipe->crtc.dev);

	timer_delete_sync(&k->flip_timer);
	kms_finish_flip(k);
	drm_crtc_vblank_off(&pipe->crtc);
	/*
	 * Always back to fb0: a client that switches the display off and then
	 * exits gets no second disable, and its last frame would stay.
	 */
	kms_show_fb0(k);
	if (pipe->crtc.state->enable) {		/* display off, mode kept */
		/* already dark: the power key did it, and only it undoes it */
		if (readl_relaxed(k->mdp + MDP_DSI_VIDEO_EN)) {
			kms_fb_blank(k, FB_BLANK_POWERDOWN);
			k->blanked = true;
		}
		return;
	}
	/* no DRM client any more */
	if (k->blanked) {
		kms_fb_blank(k, FB_BLANK_UNBLANK);
		k->blanked = false;
	}
}

static void kms_update(struct drm_simple_display_pipe *pipe,
		       struct drm_plane_state *old)
{
	struct rainier_kms *k = to_kms(pipe->crtc.dev);
	struct drm_plane_state *st = pipe->plane.state;
	struct drm_crtc *crtc = &pipe->crtc;
	struct drm_pending_vblank_event *ev = crtc->state->event;
	unsigned long flags;

	if (st->fb && crtc->state->active)
		kms_scanout(k, drm_fb_dma_get_gem_addr(st->fb, st, 0),
			    st->fb->pitches[0]);
	if (!ev)
		return;
	crtc->state->event = NULL;
	k->n_flip++;
	if (crtc->state->active && !drm_crtc_vblank_get(crtc)) {
		spin_lock_irqsave(&k->drm.event_lock, flags);
		k->flip = ev;
		spin_unlock_irqrestore(&k->drm.event_lock, flags);
		mod_timer(&k->flip_timer, jiffies + msecs_to_jiffies(FLIP_TIMEOUT_MS));
		return;
	}
	spin_lock_irqsave(&k->drm.event_lock, flags);
	drm_crtc_send_vblank_event(crtc, ev);
	spin_unlock_irqrestore(&k->drm.event_lock, flags);
}

static int kms_enable_vblank(struct drm_simple_display_pipe *pipe)
{
	struct rainier_kms *k = to_kms(pipe->crtc.dev);

	writel(MDP_INT_PRIM_VSYNC, k->mdp + MDP_INTR_CLEAR);
	writel(MDP_INT_PRIM_VSYNC, k->mdp + MDP_INTR_ENABLE);
	return 0;
}

static void kms_disable_vblank(struct drm_simple_display_pipe *pipe)
{
	struct rainier_kms *k = to_kms(pipe->crtc.dev);

	writel(0, k->mdp + MDP_INTR_ENABLE);
}

static const struct drm_simple_display_pipe_funcs kms_pipe_funcs = {
	.enable = kms_enable,
	.disable = kms_disable,
	.update = kms_update,
	.enable_vblank = kms_enable_vblank,
	.disable_vblank = kms_disable_vblank,
};

static int kms_get_modes(struct drm_connector *conn)
{
	return drm_connector_helper_get_modes_fixed(conn, &rainier_mode);
}

static const struct drm_connector_helper_funcs kms_conn_helper_funcs = {
	.get_modes = kms_get_modes,
};

static const struct drm_connector_funcs kms_conn_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* The panel may be switched off by fb0/blank: wait for flips, not vblanks. */
static void kms_commit_tail(struct drm_atomic_commit *state)
{
	struct drm_device *drm = state->dev;

	drm_atomic_helper_commit_modeset_disables(drm, state);
	drm_atomic_helper_commit_modeset_enables(drm, state);
	drm_atomic_helper_commit_planes(drm, state, 0);
	drm_atomic_helper_commit_hw_done(state);
	drm_atomic_helper_wait_for_flip_done(drm, state);
	drm_atomic_helper_cleanup_planes(drm, state);
}

static const struct drm_mode_config_helper_funcs kms_mode_config_helpers = {
	.atomic_commit_tail = kms_commit_tail,
};

static const struct drm_mode_config_funcs kms_mode_config_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static const u32 kms_formats[] = { DRM_FORMAT_XRGB8888 };

/*
 * Clients may leave their last frame up when they exit (DRM_IOCTL_MODE_CLOSEFB,
 * as wlroots does).  There is no fbdev emulation here that would take over, so
 * the last close goes back to fb0.
 */
static int kms_release(struct inode *inode, struct file *filp)
{
	struct drm_file *file = filp->private_data;
	struct drm_device *drm = file->minor->dev;
	int rc;

	drm_dev_get(drm);
	rc = drm_release(inode, filp);
	if (!atomic_read(&drm->open_count) && !drm_dev_is_unplugged(drm))
		drm_atomic_helper_shutdown(drm);
	drm_dev_put(drm);
	return rc;
}

static const struct file_operations kms_fops = {
	.owner = THIS_MODULE,
	DRM_GEM_FOPS,
	.release = kms_release,
};

static const struct drm_driver kms_driver = {
	.driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
	.name = "rainier",
	.desc = "BlackBerry Q5 panel (MDP4 scanout)",
	.major = 1,
	.fops = &kms_fops,
	DRM_GEM_DMA_DRIVER_OPS,
};

static ssize_t stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct rainier_kms *k = dev_get_drvdata(dev);

	return sysfs_emit(buf, "vsync=%u flips=%u late=%u video=%u blanked=%d\n",
			  k->n_vsync, k->n_flip, k->n_late,
			  readl_relaxed(k->mdp + MDP_DSI_VIDEO_EN), k->blanked);
}
static DEVICE_ATTR_RO(stats);

static struct attribute *kms_attrs[] = { &dev_attr_stats.attr, NULL };
ATTRIBUTE_GROUPS(kms);

static void kms_put_fbdev(void *dev)
{
	put_device(dev);
}

/* fb0 of rainier_fb: the child "fb0" of its platform device "q20-fb". */
static int kms_find_fb(struct rainier_kms *k)
{
	struct device *parent, *dev;

	parent = bus_find_device_by_name(&platform_bus_type, NULL, "q20-fb");
	if (!parent)
		return -ENODEV;
	dev = device_find_child_by_name(parent, "fb0");
	put_device(parent);
	if (!dev)
		return -ENODEV;
	k->fbdev = dev;
	k->fbi = dev_get_drvdata(dev);
	return devm_add_action_or_reset(k->drm.dev, kms_put_fbdev, dev);
}

static int kms_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct rainier_kms *k;
	struct drm_device *drm;
	int irq, rc;

	k = devm_drm_dev_alloc(dev, &kms_driver, struct rainier_kms, drm);
	if (IS_ERR(k))
		return PTR_ERR(k);
	drm = &k->drm;
	platform_set_drvdata(pdev, k);
	timer_setup(&k->flip_timer, kms_flip_timeout, 0);

	rc = kms_find_fb(k);
	if (rc || !k->fbi || strcmp(k->fbi->fix.id, "rainierfb"))
		return dev_err_probe(dev, rc ?: -ENODEV, "no rainier_fb video scanout\n");
	k->mdp = devm_ioremap(dev, MDP_PHYS, MDP_SIZE);
	if (!k->mdp)
		return -ENOMEM;
	if (readl_relaxed(k->mdp + MDP_RGB1_SRCP0_ADDR) != k->fbi->fix.smem_start)
		return dev_err_probe(dev, -EBUSY, "RGB1 does not show fb0 (0x%08x)\n",
				     readl_relaxed(k->mdp + MDP_RGB1_SRCP0_ADDR));
	np = of_find_compatible_node(NULL, NULL, "blackberry,rainier-fb");
	irq = of_irq_get_byname(np, "mdp");
	of_node_put(np);
	if (irq <= 0)
		return dev_err_probe(dev, irq ?: -ENXIO, "no MDP interrupt\n");

	rc = drmm_mode_config_init(drm);
	if (rc)
		return rc;
	drm->mode_config.min_width = drm->mode_config.min_height = 1;
	drm->mode_config.max_width = drm->mode_config.max_height = 2048;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &kms_mode_config_funcs;
	drm->mode_config.helper_private = &kms_mode_config_helpers;

	drm_connector_helper_add(&k->conn, &kms_conn_helper_funcs);
	rc = drm_connector_init(drm, &k->conn, &kms_conn_funcs, DRM_MODE_CONNECTOR_DSI);
	if (rc)
		return rc;
	k->conn.status = connector_status_connected;
	rc = drm_simple_display_pipe_init(drm, &k->pipe, &kms_pipe_funcs, kms_formats,
					  ARRAY_SIZE(kms_formats), NULL, &k->conn);
	if (rc)
		return rc;
	rc = drm_vblank_init(drm, 1);
	if (rc)
		return rc;
	drm_mode_config_reset(drm);

	writel(0, k->mdp + MDP_INTR_ENABLE);
	writel(~0, k->mdp + MDP_INTR_CLEAR);
	rc = devm_request_irq(dev, irq, kms_irq, 0, "rainier-kms", k);
	if (rc)
		return dev_err_probe(dev, rc, "MDP interrupt %d\n", irq);
	rc = drm_dev_register(drm, 0);
	if (rc)
		return rc;
	/* a VT switch around suspend would light a dark panel */
	pm_vt_switch_required(dev, false);
	dev_info(dev, "fb0 at 0x%08lx is shown until a DRM client sets a mode\n",
		 k->fbi->fix.smem_start);
	return 0;
}

static void kms_remove(struct platform_device *pdev)
{
	struct rainier_kms *k = platform_get_drvdata(pdev);

	pm_vt_switch_unregister(&pdev->dev);
	drm_dev_unregister(&k->drm);
	drm_atomic_helper_shutdown(&k->drm);
	timer_shutdown_sync(&k->flip_timer);
	writel(0, k->mdp + MDP_INTR_ENABLE);
	kms_show_fb0(k);
}

static void kms_shutdown(struct platform_device *pdev)
{
	struct rainier_kms *k = platform_get_drvdata(pdev);

	if (!k)
		return;
	drm_atomic_helper_shutdown(&k->drm);
	writel(0, k->mdp + MDP_INTR_ENABLE);
	kms_show_fb0(k);
}

/*
 * No register access between suspend and resume: bus clocks and crystals are
 * off.  The panel keeps the state fb0/blank gave it.
 */
static int kms_suspend(struct device *dev)
{
	struct rainier_kms *k = dev_get_drvdata(dev);

	return drm_mode_config_helper_suspend(&k->drm);
}

static int kms_resume(struct device *dev)
{
	struct rainier_kms *k = dev_get_drvdata(dev);

	return drm_mode_config_helper_resume(&k->drm);
}

static DEFINE_SIMPLE_DEV_PM_OPS(kms_pm_ops, kms_suspend, kms_resume);

static struct platform_driver kms_platform_driver = {
	.probe = kms_probe,
	.remove = kms_remove,
	.shutdown = kms_shutdown,
	.driver = { .name = "rainier-kms", .dev_groups = kms_groups,
		    .pm = pm_sleep_ptr(&kms_pm_ops) },
};

static struct platform_device *kms_pdev;

static int __init rainier_kms_init(void)
{
	const struct platform_device_info info = {
		.name = "rainier-kms",
		.id = PLATFORM_DEVID_NONE,
		.dma_mask = DMA_BIT_MASK(32),
	};
	int rc = platform_driver_register(&kms_platform_driver);

	if (rc)
		return rc;
	kms_pdev = platform_device_register_full(&info);
	if (IS_ERR(kms_pdev)) {
		platform_driver_unregister(&kms_platform_driver);
		return PTR_ERR(kms_pdev);
	}
	return 0;
}
module_init(rainier_kms_init);

static void __exit rainier_kms_exit(void)
{
	platform_device_unregister(kms_pdev);
	platform_driver_unregister(&kms_platform_driver);
}
module_exit(rainier_kms_exit);

MODULE_DESCRIPTION("DRM/KMS on rainier_fb's MDP4 scanout (BlackBerry Q5)");
MODULE_LICENSE("GPL");
