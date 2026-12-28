// SPDX-License-Identifier: GPL-2.0-only
/* Copyright The bb2droid Authors */
/*
 * BlackBerry Classic (Q20): the first picture on the panel (CONFIG_Q20_FB).
 * For the test configuration.
 *
 * The panel is LCD-58807-001, 720x720, on DSI1 in command mode with two data
 * lanes; the pixels come from MDP 4.x through DMA_P; the backlight and the
 * panel bias are an LM3585 on I2C.  Linux is entered from a running BB10, so
 * the panel is initialised, shows BB10's last picture from its own memory
 * and is lit.  But BB10 powers the DSI host, its PLL and PHY down whenever
 * the picture does not change (read on the device: DSI_CTRL
 * 0x30000000, PLL_CTRL_0 0, PLL_STATUS 0, lane and strength registers at
 * their reset values), gates the MDP core clock, switches the MDP power
 * domain off (MDP_GFS_CTL 0x3f) and holds MDP and the DSI1 core in reset
 * (SW_RESET_CORE 0x0222f2cc, SW_RESET_AHB 0x5c8f, SW_RESET_AXI 0xe2f0).
 * This file brings up what belongs to the SoC and pushes frames:
 *
 *   clocks   multimedia clock controller only: the AHB branches of DSI1 and
 *            MDP, mdp_axi, the MDP core clock (as BB10 programmed it: PLL8
 *            / 5 = 76.8 MHz, second bank; its M/N counter enable is set
 *            here) and the DSI1 pixel, core, byte and escape clocks.
 *   power    the MDP footswitch in the order of footswitch-8x60.c and the
 *            resets of MDP (core, AHB, AXI) and DSI1 (core, AHB, AMP).  No
 *            other core's reset bit is written.
 *   DSI      PHY regulator, calibration, lanes, PLL (bit clock 474 MHz) and
 *            the host in command mode, in the order of mipi_dsi_on() of
 *            this tree (drivers/video/msm, not built).  The numbers are the
 *            ones BB10's own display code writes; the host
 *            registers that survive BB10's power-down agree with them.
 *   MDP      RGB1 -> layer mixer 0 -> overlay processor 0 -> DMA_P, direct
 *            out to the DSI command interface (path "ov"), or DMA_P reading
 *            an RGB888 copy from memory (path "dma").  Tear check off.
 *   SMMU     the two MDP SMMUs are read and, where a context has
 *            translation switched on, it is switched off: frames are
 *            fetched by physical address.
 *
 * What it does NOT touch: the PMIC (the panel rails L2 and L10 are on, read
 * on the device, and nothing here can switch them), the LM3585
 * (no I2C: bias and backlight stay as BB10 set them), the RPM, any pin
 * configuration, and - unless the "reset" and "panel-init" steps are asked
 * for - the panel itself, which only receives frame data.
 *
 * Everything is a named step so that a test can go one step at a time from
 * the USB shell.  Steps log what they found and what they wrote; a chain
 * stops at the first step that fails.
 *
 *   snap        log the clock controller, pins and, where their clocks run,
 *               the DSI and MDP registers.  Writes nothing.
 *   clk         bus and core clocks of DSI1 and MDP, the MDP power domain,
 *               the MDP resets
 *   smmu        read the MDP SMMUs; switch translation off where it is on
 *   smmu-ro     the same, read only
 *   dsi         the DSI1 core is put in reset, PHY, PLL and link clocks
 *               are started, the reset is released and the host is
 *               programmed (command mode, LP commands).  Ends with
 *               ulps-exit.  Run mdp after it.
 *   ulps-exit   take the DSI lanes out of ULPS if they are in it (BB10
 *               parks them there while the picture stands still)
 *   mdp         MDP core reset, then the registers for the chosen path,
 *               interrupts
 *   bars        colour bars and big letters into the frame buffer
 *   frame       push one frame and wait for it
 *   rddpm       read the panel's power mode (0Ah) over DSI
 *   id          read the panel's ID1 and ID2 (DAh, DBh)
 *   window      DCS 2Ah/2Bh: full 720x720 window
 *   reset       pulse the panel reset line (TLMM 97).  The panel forgets
 *               everything: follow with panel-init.
 *   panel-init  the 60 stock initialisation packets, Sleep Out, 125 ms
 *   sleepout    Sleep Out (11h), 125 ms
 *   dispon      Display On (29h), 50 ms
 *   fb          register the frame buffer (/dev/fb0) and refresh the panel
 *               from it ten times a second
 *   auto, noauto   start and stop that refresh
 *   mdp-reset   software reset of overlay 0 and DMA_P
 *   te          sample the TE pin (TLMM 0) for 300 ms; read only
 *
 * Kernel command line:
 *   q20_fb=off       (default) nothing is mapped, read or written
 *   q20_fb=manual    map and allocate, run nothing; steps come from sysfs
 *   q20_fb=snap      manual, then the "snap" step
 *   q20_fb=takeover  clk+smmu+dsi+mdp+bars+frame+rddpm+fb: the panel is not
 *                    reset and gets no command before the first frame.  A
 *                    read that fails does not stop the chain, and when it
 *                    leaves the host busy the host and MDP are set up again
 *                    before fb starts the refresh
 *   q20_fb=reinit    clk+smmu+dsi+reset+panel-init+mdp+bars+frame+dispon+
 *                    rddpm+fb: the stock power-on sequence without the rails
 *   q20_fb=a+b+c     any chain of steps
 * The chain starts board_q20_display.delay_ms (4000) after the initcall, so
 * that /init is already logging and the USB shell is up.
 *
 * sysfs, /sys/devices/platform/q20-fb/:
 *   cmd    write a chain ("frame", "dsi+mdp+frame"); the result is in dmesg
 *   stats  counters and the last status words, one line
 * Parameters, /sys/module/board_q20_display/parameters/ (also
 * board_q20_display.<name>=<value> on the command line): see the
 * module_param block below.
 *
 * The power domain, the resets, the frame accounting and the interrupt
 * masking below are what the device turned out to need.
 *
 * ULPS: BB10 hands the link over
 * with both data lanes and the clock lane in the ultra low power state
 * (DSI_LANE_CTRL 0x13, DSI_LANE_STATUS 0x404).  Neither the DSI1 core reset
 * nor the PHY reset of the dsi step changes that, the host reports every
 * frame as sent, and the panel receives nothing.  Written from the shell,
 * LANE_CTRL 0x1313, 0x1300, 0 with 2 ms between them brought LANE_STATUS to
 * 0x1717; after that RDDPM read 0x9c and the bars were on the glass.
 * q20_fb_dsi_ulps_exit() is that sequence.
 *
 * Frames on request.  The refresh work alone puts a picture on the glass
 * ten times a second, and that caps a composer that draws faster: with the
 * GPU drawing, the panel showed exactly 10 frames a second while
 * SurfaceFlinger ran at 15.  So /dev/fb0 takes two ioctls:
 *
 *   Q20FB_IOC_PUSH  _IO('Q', 0x20), argument = flags
 *       Send the frame buffer to the panel once.  Without flags the call
 *       returns when MDP and the DSI host have reported the frame as sent
 *       (0) or have not within 200 ms (-ETIMEDOUT), as the "frame" step
 *       does.  With Q20FB_PUSH_ASYNC (1) the frame is queued and the call
 *       returns at once.
 *   Q20FB_IOC_WAIT  _IO('Q', 0x21)
 *       Wait until no frame is on its way; returns the result of the last
 *       pushed one.  The writer calls it before it changes the buffer: MDP
 *       reads the buffer for the whole transfer (about 13 ms, below).
 *
 * The first push stops the ten-a-second refresh ("push mode").  From then
 * on the refresh work only sends a frame when nothing was pushed for
 * idle_ms (1000; 0: never), so a console or a dead composer still shows.
 * board_q20_display.push=0 makes both ioctls fail with -ENOTTY and keeps
 * the old behaviour; nothing changes for a user that never calls them.
 *
 * How fast: a frame is 720 x 720 x 3 bytes = 1 555 200 bytes of RGB888 in
 * DCS long packets.  Two lanes at 474 Mbit/s carry 118.5 MB/s, so the pixels
 * alone take 13.1 ms (14.4 ms at 431): at most 76 frames a second, which
 * is the 76 "MDP done" a second a busy host raised on the device.  The
 * push statistics (push_us in stats) are the measured figure.
 *
 * Tearing: the panel is told to raise TE (35h 00h, 44h 01h D9h in the stock
 * initialisation) and TLMM 0 is on function 1 (MDP_VSYNC_P), but tear check
 * stays off here: nothing has shown yet that the pulse arrives.  The "te"
 * step samples the pin for 300 ms and logs the edges; it writes nothing.
 *
 * Colour order: with board_q20_display.swap=1 MDP reads the buffer as
 * R, G, B, x and the frame buffer says so (red.offset 0), so that a writer
 * holding RGBA pixels copies rows instead of exchanging bytes.  The colour
 * bars, the palette and the frame buffer console follow.
 */
#define pr_fmt(fmt) "q20: fb: " fmt

#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/platform_device.h>
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/err.h>
#include <linux/fb.h>
#include <linux/font.h>
#include <linux/gfp.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/interrupt.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/kexec.h>
#include <linux/reboot.h>
#include <linux/math64.h>
#include <linux/sched.h>
#include <linux/ioctl.h>
#include <linux/string.h>

#include <asm/cacheflush.h>
#include <asm/bug.h>
#include <asm/signal.h>
#include <asm/ptrace.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/i2c.h>

#include "rainier_fb_panel.h"


static int rainier_mdp_irq;
static int rainier_dsi1_irq;
#define MDP_IRQ  rainier_mdp_irq
#define DSI1_IRQ rainier_dsi1_irq

#define Q20_XRES		720
#define Q20_YRES		720
#define Q20_FB_BPP		4			/* bytes: B, G, R, x */
#define Q20_FB_STRIDE		(Q20_XRES * Q20_FB_BPP)
#define Q20_FB_BYTES		(Q20_FB_STRIDE * Q20_YRES)
#define Q20_SH_STRIDE		(Q20_XRES * 3)		/* path "dma": RGB888 copy */
#define Q20_SH_BYTES		(Q20_SH_STRIDE * Q20_YRES)
#define Q20_BUF_ORDER		9			/* 2 MiB each */

/* ---- physical addresses (mach/msm_iomap-8960.h, devices-8960.c, mipi_dsi.h) */
#define Q20_MMCC_PHYS		0x04000000
#define Q20_DSI1_PHYS		0x04700000
#define Q20_MDP_PHYS		0x05100000
#define Q20_MDP_SIZE		0x000F0000
#define Q20_SFPB_PHYS		0x05700000
#define Q20_SMMU_MDP0_PHYS	0x07500000
#define Q20_SMMU_MDP1_PHYS	0x07600000
#define Q20_SMMU_SIZE		0x00100000
#define Q20_TLMM_GPIO_PHYS	0x00801000	/* GPIO_CFGn = +0x10 * n, GPIO_IN_OUTn = +4 */
#define Q20_GCC_PHYS		0x00903000	/* 0x158 BB_PLL8_STATUS, 0x4C0 BB_PLL_ENA_SC0 */

/* ---- multimedia clock controller (clock-8960.c of this tree) ------------- */
#define MM_AHB_EN		0x008	/* b9 dsi1_m_p, b10 mdp_p, b15 smmu_p, b18 dsi1_s_p, b24 amp_p */
#define MM_MAXI_EN		0x018	/* b23 mdp_axi */
#define MM_DSI1_CC		0x04C	/* DSI1 core clock: b0 branch, b2 root, b5 mnd_en, b7:6 mode */
#define MM_DSI1_MD		0x050
#define MM_DSI1_NS		0x054
#define MM_MISC_CC		0x058
#define MM_MISC_CC2		0x05C
#define MM_DSI1_BYTE_CC		0x090	/* b0 branch, b2 root */
#define MM_DSI1_BYTE_NS		0x0B0	/* b15:12 divider - 1 */
#define MM_MDP_CC		0x0C0	/* b0 branch, b2 root, b11 bank; bank0: b8 mnd_en, b10:9 mode; bank1: b5, b7:6 */
#define MM_MDP_MD0		0x0C4
#define MM_MDP_MD1		0x0C8
#define MM_DSI1_ESC_CC		0x0CC	/* b0 branch, b2 root */
#define MM_MDP_NS		0x0D0	/* bank0: b29:22 ~(N-M), b5:3 source; bank1: b21:14, b2:0 */
#define MM_DSI1_ESC_NS		0x11C	/* b15:12 divider - 1 */
#define MM_DSI_PIXEL_CC		0x130
#define MM_DSI_PIXEL_MD		0x134
#define MM_DSI_PIXEL_NS		0x138
#define MM_MDP_LUT_CC		0x16C	/* b0 branch */
#define MM_MDP_GFS_CTL		0x190	/* b8 enable, b5 clamp */
#define MM_SW_RESET_AXI		0x208	/* b13 mdp_axi */
#define MM_SW_RESET_AHB		0x20C	/* b3 mdp_p, b5 dsi1_s_p, b6 dsi1_m_p */
#define MM_SW_RESET_CORE	0x210	/* b7 dsi1, b20 amp_p, b21 mdp */
#define MM_VEC_B		0x1CC	/* halt: b21 dsi1_byte */
#define MM_VEC_C		0x1D0	/* halt: b10 mdp */
#define MM_VEC_E		0x1D8	/* halt: b8 mdp_axi */
#define MM_VEC_F		0x1DC	/* halt: b11 mdp_p, b18 amp_p, b19 dsi1_m_p, b21 dsi1_s_p, b22 smmu_p */
#define MM_VEC_I		0x1E8	/* halt: b1 dsi1_esc, b13 lut_mdp */

#define AHB_DSI1_M		BIT(9)
#define AHB_MDP			BIT(10)
#define AHB_SMMU		BIT(15)
#define AHB_DSI1_S		BIT(18)
#define AHB_AMP			BIT(24)
#define HALT_F_MDP_P		BIT(11)
#define HALT_F_AMP_P		BIT(18)
#define HALT_F_DSI1_M_P		BIT(19)
#define HALT_F_DSI1_S_P		BIT(21)
#define HALT_F_SMMU_P		BIT(22)
#define MM_SRC_PLL8		2	/* pll8_to_mm_mux */
#define GFS_ENABLE		BIT(8)
#define GFS_CLAMP		BIT(5)
#define RST_AXI_MDP		BIT(13)
#define RST_AHB_MDP		BIT(3)
#define RST_AHB_DSI1		(BIT(5) | BIT(6))
#define RST_CORE_DSI1		BIT(7)
#define RST_CORE_AMP		BIT(20)
#define RST_CORE_MDP		BIT(21)

#define GCC_BB_PLL8_STATUS	0x158
#define GCC_BB_PLL_ENA_SC0	0x4C0
#define GCC_PLL8_VOTE		BIT(8)
#define GCC_PLL8_ACTIVE		BIT(16)

/* ---- DSI1 host (mipi_dsi_host.c, msm_dss_io_8960.c of this tree) --------- */
#define DSI_CTRL		0x000
#define DSI_STATUS		0x004
#define DSI_FIFO_STATUS		0x008
#define DSI_CMD_DMA_CTRL	0x038	/* b28 from memory, b26 low power */
#define DSI_CMD_MDP_CTRL	0x03C
#define DSI_CMD_MDP_DCS		0x040
#define DSI_DMA_CMD_OFFSET	0x044
#define DSI_DMA_CMD_LENGTH	0x048
#define DSI_STREAM0_CTRL	0x054
#define DSI_STREAM0_TOTAL	0x058
#define DSI_STREAM1_CTRL	0x05C
#define DSI_STREAM1_TOTAL	0x060
#define DSI_ACK_ERR_STATUS	0x064
#define DSI_RDBK_DATA0		0x068
#define DSI_TRIG_CTRL		0x080
#define DSI_CMD_DMA_TRIGGER	0x08C
#define DSI_CMD_MDP_TRIGGER	0x090
#define DSI_LANE_STATUS		0x0A4	/* b9:8 data lanes, b12 clock lane: NOT in ULPS */
#define DSI_LANE_CTRL		0x0A8	/* ULPS request b1:0, b4; ULPS exit b9:8, b12 */
#define DSI_LANE_SWAP		0x0AC
#define DSI_DLN0_PHY_ERR	0x0B0
#define DSI_TIMEOUT_STATUS	0x0BC
#define DSI_CLKOUT_TIMING	0x0C0
#define DSI_EOT_PACKET		0x0C8
#define DSI_ERR_INT_MASK0	0x108
#define DSI_INT_CTRL		0x10C	/* status b0 dma, b8 mdp, b24 error; mask = status << 1 */
#define DSI_SOFT_RESET		0x114
#define DSI_CLK_CTRL		0x118
#define DSI_PHY_SW_RESET	0x128
#define DSI_PLL_CTRL(n)		(0x200 + 4 * (n))
#define DSI_PLL_STATUS		0x280
#define DSI_LANE(n)		(0x300 + 0x40 * (n))	/* 4 = clock lane */
#define DSI_PHY_TIMING(n)	(0x440 + 4 * (n))
#define DSI_PHY_CTRL(n)		(0x470 + 4 * (n))
#define DSI_PHY_REG(n)		(0x500 + 4 * (n))	/* PHY regulator 0..4 */
#define Q20_DSI_SAVE_N		(0x520 / 4)
#define MDP_DSI_VIDEO_EN	0xE0000	/* MDP4 DSI_VIDEO_BASE: timing generator on */
#define DSI_PHY_STRENGTH(n)	(0x480 + 4 * (n))
#define DSI_PHY_BIST(n)		(0x48C + 4 * (n))	/* 0..4 */
#define DSI_PHY_LDO		0x4B0
#define DSI_PHY_REG(n)		(0x500 + 4 * (n))
#define DSI_PHY_CAL_STATUS	0x550

#define DSI_INT_DMA_DONE	BIT(0)
#define DSI_INT_DMA_MASK	BIT(1)
#define DSI_INT_MDP_DONE	BIT(8)
#define DSI_INT_MDP_MASK	BIT(9)
#define DSI_INT_ERROR		BIT(24)
#define DSI_INT_ERROR_MASK	BIT(25)

/* two data lanes and the clock lane */
#define DSI_ULPS_REQUEST	(BIT(4) | BIT(1) | BIT(0))
#define DSI_ULPS_EXIT		(BIT(12) | BIT(9) | BIT(8))
#define DSI_ULPS_NOT_ACTIVE	(BIT(12) | BIT(9) | BIT(8))	/* in DSI_LANE_STATUS */

#define DSI_HDR_LAST		BIT(31)
#define DSI_HDR_LONG		BIT(30)
#define DSI_HDR_BTA		BIT(29)
#define DSI_HDR_DTYPE(t)	(((t) & 0x3f) << 16)
#define DSI_HDR_DATA2(d)	(((d) & 0xff) << 8)
#define DSI_HDR_DATA1(d)	((d) & 0xff)
#define DSI_HDR_WC(n)		((n) & 0xffff)

#define DT_DCS_WRITE		0x05
#define DT_GEN_READ1		0x14
#define DT_DCS_WRITE1		0x15
#define DT_GEN_LWRITE		0x29
#define DT_MAX_PKTSIZE		0x37
#define DT_DCS_LWRITE		0x39

/* ---- MDP 4.x (mdp4_util.c, mdp4_overlay.c, mdp4_overlay_dsi_cmd.c) -------- */
#define MDP_VERSION		0x00000
#define MDP_OVERLAY0_START	0x00004
#define MDP_DMA_P_START		0x0000C
#define MDP_SW_RESET		0x0001C
#define MDP_DISP_INTF_SEL	0x00038
#define MDP_RESET_STATUS	0x0003C
#define MDP_MAX_RD_PENDING	0x0004C
#define MDP_INTR_ENABLE		0x00050
#define MDP_INTR_STATUS		0x00054
#define MDP_INTR_CLEAR		0x00058
#define MDP_DSI_CMD_MODE_ID	0x000A0
#define MDP_DSI_CMD_MODE_TRIG	0x000A4
#define MDP_CS_CONTROLLER0	0x000C0
#define MDP_CS_CONTROLLER1	0x000C4
#define MDP_TEAR_CHECK_EN	0x0020C
#define MDP_OVP0_CFG		0x10004	/* 1 direct out, 8 to memory (BLT) */
#define MDP_OVP0_SIZE		0x10008
#define MDP_OVP0_ADDR		0x1000C
#define MDP_OVP0_STRIDE		0x10010
#define MDP_OVP0_OPMODE		0x10014
#define MDP_LM_IN_CFG_UPDATE	0x100FC
#define MDP_LM_IN_CFG		0x10100
#define MDP_OVP0_BLEND(n)	(0x10104 + 0x20 * (n))	/* op, +4 fg alpha, +8 bg alpha */
#define MDP_REG_FLUSH		0x18000	/* b0 mixer 0, b2.. pipes VG1, VG2, RGB1, RGB2 */
#define MDP_PIPE(n)		(0x20000 + 0x10000 * (n))	/* VG1, VG2, RGB1, RGB2 */
#define MDP_PIPE_RGB1		2
#define MDP_PIPE_SRC_SIZE	0x0000
#define MDP_PIPE_SRC_XY		0x0004
#define MDP_PIPE_DST_SIZE	0x0008
#define MDP_PIPE_DST_XY		0x000C
#define MDP_PIPE_SRCP0_ADDR	0x0010
#define MDP_PIPE_SRC_YSTRIDE	0x0040
#define MDP_PIPE_SRC_FORMAT	0x0050
#define MDP_PIPE_SRC_UNPACK	0x0054
#define MDP_PIPE_OP_MODE	0x0058
#define MDP_PIPE_PHASEX_STEP	0x005C
#define MDP_PIPE_PHASEY_STEP	0x0060
#define MDP_PIPE_FETCH_CFG	0x1004
#define MDP_DMA_P_CFG		0x90000
#define MDP_DMA_P_SIZE		0x90004
#define MDP_DMA_P_ADDR		0x90008
#define MDP_DMA_P_STRIDE	0x9000C
#define MDP_DMA_P_XY		0x90010
#define MDP_DMA_P_FETCH_CFG	0x91004

#define MDP_INT_OVERLAY0_DONE	BIT(0)
#define MDP_INT_DMA_P_DONE	BIT(4)
#define MDP_INT_PRIM_UNDERRUN	BIT(8)

/*
 * A 32 bit pixel as Linux frame buffers have it: bytes B, G, R, x in memory.
 * mdp4_overlay_format2pipe(MDP_BGRA_8888) without the alpha enable:
 * unpack_count 3, bpp 4, 8 bits per component, tight; element0 (the first
 * byte) = C1_B_Cb (1), then C0_G_Y (0), C2_R_Cr (2), C3_ALPHA (3).
 */
#define MDP_FMT_BGRX8888	0x000266FF
#define MDP_UNPACK_BGRX		0x03020001
#define MDP_UNPACK_RGBX		0x03010002
/* DMA_DITHER_EN | DMA_PACK_PATTERN_RGB | 8 bits per component */
#define MDP_DMA_P_CFG_RGB888	0x0100213F
#define MDP_DMA_P_CFG_BGR888	0x0100123F
#define MDP_PHASE_STEP_1X	0x20000000

/* ---- MDP SMMUs (mach/iommu_hw-8xxx.h) ------------------------------------ */
#define SMMU_CTX(n)		((n) << 12)
#define SMMU_SCTLR		0x000
#define SMMU_TTBR0		0x010
#define SMMU_TTBCR		0x018
#define SMMU_FSR		0x020
#define SMMU_M2VCBR(n)		(0xFF000 + 4 * (n))
#define SMMU_CBACR(n)		(0xFF800 + 4 * (n))
#define SMMU_CR			0xFFF80
#define SMMU_ESR		0xFFF88
#define SMMU_REV		0xFFFF4
#define SMMU_IDR		0xFFFF8
#define SMMU_SCTLR_M		BIT(0)

/* ---- pins ----------------------------------------------------------------- */
#define Q20_GPIO_TE		0	/* MDP_VSYNC_P: function 1 on the device */
#define Q20_GPIO_LCD_RESET	97
#define TLMM_CFG(n)		(0x10 * (n))
#define TLMM_IN_OUT(n)		(0x10 * (n) + 4)
#define TLMM_CFG_FUNC(v)	(((v) >> 2) & 0xf)
#define TLMM_CFG_OE		BIT(9)

/* ---- parameters ----------------------------------------------------------- */

static int q20_fb_delay_ms = 500;
module_param_named(delay_ms, q20_fb_delay_ms, int, 0644);
MODULE_PARM_DESC(delay_ms, "start of the q20_fb= chain after the initcall");

static int q20_fb_path;
module_param_named(path, q20_fb_path, int, 0644);
MODULE_PARM_DESC(path, "0: RGB1 -> mixer 0 -> DMA_P direct out; 1: DMA_P from an RGB888 copy");

static int q20_fb_rate = 474;
module_param_named(rate, q20_fb_rate, int, 0644);
MODULE_PARM_DESC(rate, "DSI bit clock in MHz: 474 or 431");

static int q20_fb_clkset;
module_param_named(clkset, q20_fb_clkset, int, 0644);
MODULE_PARM_DESC(clkset, "0: pixel and core dividers of this tree (PLL_CTRL_10 7); 1: keep the MD/NS found, PLL_CTRL_10 3");

static int q20_fb_irq = 1;
module_param_named(irq, q20_fb_irq, int, 0644);
MODULE_PARM_DESC(irq, "1: MDP and DSI interrupts; 0: poll the status registers");

static int q20_fb_swap;
module_param_named(swap, q20_fb_swap, int, 0644);
MODULE_PARM_DESC(swap, "1: exchange red and blue");

static int q20_fb_refresh_ms = 100;
module_param_named(refresh_ms, q20_fb_refresh_ms, int, 0644);

static int q20_fb_keep_ctrl_hi = 1;
module_param_named(keep_ctrl_hi, q20_fb_keep_ctrl_hi, int, 0644);
MODULE_PARM_DESC(keep_ctrl_hi, "1: keep DSI_CTRL bits 31:28 as found (0x3 on the device)");

static int q20_fb_mdp_trig;
module_param_named(mdp_trig, q20_fb_mdp_trig, int, 0644);
MODULE_PARM_DESC(mdp_trig, "DSI trigger for MDP data: 0 none (stock), 4 software");

static int q20_fb_lp = 1;
module_param_named(lp, q20_fb_lp, int, 0644);
MODULE_PARM_DESC(lp, "1: DSI commands in low power mode; 0: high speed");

static int q20_fb_esc_div;
module_param_named(esc_div, q20_fb_esc_div, int, 0644);
MODULE_PARM_DESC(esc_div, "byte clock / escape clock: 0 keeps DSI1_ESC_NS as found");

static int q20_fb_phy_ctrl0 = 0x4f;
module_param_named(phy_ctrl0, q20_fb_phy_ctrl0, int, 0644);
MODULE_PARM_DESC(phy_ctrl0, "DSIPHY_CTRL_0: 0x4f stock trace, 0x5f this tree's panels");

static int q20_fb_hard_reset = 1;
module_param_named(hard_reset, q20_fb_hard_reset, int, 0644);
MODULE_PARM_DESC(hard_reset, "1: the dsi step pulses the DSI1 core reset and the mdp step the MDP core reset");

static int q20_fb_force_reset;
module_param_named(force_reset, q20_fb_force_reset, int, 0644);
MODULE_PARM_DESC(force_reset, "1: the reset step pulses TLMM 97 even when the line was found low");

static int q20_fb_push = 1;
module_param_named(push, q20_fb_push, int, 0644);
MODULE_PARM_DESC(push, "1: /dev/fb0 takes Q20FB_IOC_PUSH and Q20FB_IOC_WAIT; 0: -ENOTTY, refresh by timer only");

static int q20_fb_idle_ms = 1000;
module_param_named(idle_ms, q20_fb_idle_ms, int, 0644);
MODULE_PARM_DESC(idle_ms, "push mode: refresh by timer after this long without a push; 0: never");

static int q20_fb_pocket_stop;
module_param_named(pocket_stop, q20_fb_pocket_stop, int, 0644);
MODULE_PARM_DESC(pocket_stop, "video mode, on fb blank: 0 nothing (default), 1 stop the MDP timing generator, 2 also power the DSI PLL/PHY/host down and replay the registers on unblank");

static int q20_fb_panel_sleep;
module_param_named(panel_sleep, q20_fb_panel_sleep, int, 0644);
MODULE_PARM_DESC(panel_sleep, "video mode, on fb blank: 1 send the panel Display Off + Sleep In, and Sleep Out + Display On on unblank; 0 nothing (default)");

static int q5_fb_panel_off;
module_param_named(panel_off, q5_fb_panel_off, int, 0644);
MODULE_PARM_DESC(panel_off, "video mode, on fb blank: 1 switch the JDI panel and its supply off, program it from reset on unblank (instead of pocket_stop and panel_sleep); 0 no (default)");

static int q20_fb_blank_max_ms;
module_param_named(blank_max_ms, q20_fb_blank_max_ms, int, 0644);
MODULE_PARM_DESC(blank_max_ms, "test safety net: unblank by itself this long after a blank; 0: never (default)");

/* /dev/fb0 ioctls; the argument of PUSH is the flags word itself */
#define Q20FB_IOC_PUSH		_IO('Q', 0x20)
#define Q20FB_IOC_WAIT		_IO('Q', 0x21)
#define Q20FB_PUSH_ASYNC	1

/* ---- state ---------------------------------------------------------------- */

struct q20_fb_buf {
	struct page *pages;
	void *virt;		/* write-combining */
	unsigned long phys;
};

static struct q20_fb_dev {
	struct mutex lock;
	struct platform_device *pdev;
	void __iomem *mmcc, *dsi, *mdp, *sfpb, *tlmm, *gcc;
	void __iomem *smmu[2];
	struct q20_fb_buf fb, shadow, cmd;
	struct fb_info *info;
	u32 palette[16];
	struct delayed_work boot_work, refresh_work;
	wait_queue_head_t wq;
	char chain[160];

	bool clk_ready, dsi_ready, mdp_ready, fb_registered, auto_refresh;
	bool video_on;		/* video-mode scanout live */

	/* pocket-sleep scanout stop (.fb_blank, pocket_stop) */
	int blank_level;	/* 0 running, else the pocket_stop level in force */
	bool panel_asleep;	/* Sleep In sent by .fb_blank */
	unsigned int n_vdcs, n_vdcs_fail;
	u32 tg_saved;		/* MDP DSI video timing generator enable */
	u32 dsi_saved[Q20_DSI_SAVE_N];	/* DSI1 0x000..0x51c as found at blank */
	struct delayed_work unblank_work;
	/* panel_off (blank_level 3) */
	struct i2c_adapter *bl_i2c;	/* the LM3585's bus */
	int bl_saved[3];		/* its registers 2, 3 and 8 */
	u32 ctrl_saved, dma_ctrl_saved;
	bool panel_jdi, panel_unfit;
	unsigned int n_blank, n_unblank, n_pll_fail;
	bool mdp_irq_on, dsi_irq_on, irq_storm;
	bool frame_pending;	/* a kick is waiting for the DSI host's "MDP done" */
	spinlock_t irq_lock;	/* DSI_INT_CTRL masks */
	unsigned int n_dsi_stray;	/* "MDP done" with no frame kicked */
	int mdp_path;		/* as programmed by the mdp step */
	bool mdp_swap;		/* as programmed: the buffer is R, G, B, x */

	/* frames on request */
	struct workqueue_struct *push_wq;
	struct work_struct push_work;
	bool push_mode;		/* a push was seen: the timer only fills gaps */
	unsigned long last_push;	/* jiffies */
	int push_rc;
	unsigned int n_push, n_push_async, n_push_fail, n_push_recover, n_auto_skip;
	unsigned int push_us_last, push_us_max;
	u64 push_us_sum;

	/* interrupt side */
	unsigned int n_mdp_irq, n_ov_done, n_dmap_done, n_underrun;
	unsigned int n_dsi_irq, n_dsi_dma, n_dsi_mdp, n_dsi_err;
	u32 last_mdp_st, last_dsi_st;
	u32 err_ack, err_timeout, err_fifo, err_status, err_dln0;
	unsigned long burst_start;
	unsigned int burst;

	/* process side */
	unsigned int frames, frame_ok, frame_fail, fail_run;
	unsigned int cmd_ok, cmd_fail;
	unsigned int ulps_exit_ok, ulps_exit_fail, ulps_fail_run;
	unsigned int rehost;	/* host and MDP set up again after a failed read */
	int rddpm, id1, id2;	/* -1 not read, -2 failed */
	u32 mdp_version;
	char last_step[24];
	int last_rc;
} q20fb;

static volatile int q20_fb_guard;	/* an external abort is expected */
static volatile int q20_fb_aborted;
static unsigned long q20_fb_guard_until;	/* late asynchronous aborts */

#define MM(o)	(q20fb.mmcc + (o))
#define DSI(o)	(q20fb.dsi + (o))
#define MDP(o)	(q20fb.mdp + (o))

static inline u32 mm_r(u32 o) { return readl_relaxed(MM(o)); }
static inline void mm_w(u32 v, u32 o) { writel_relaxed(v, MM(o)); mb(); }
static inline u32 dsi_r(u32 o) { return readl_relaxed(DSI(o)); }
static inline void dsi_w(u32 v, u32 o) { writel_relaxed(v, DSI(o)); wmb(); }
static inline u32 mdp_r(u32 o) { return readl_relaxed(MDP(o)); }
static inline void mdp_w(u32 v, u32 o) { writel_relaxed(v, MDP(o)); wmb(); }

/* True when @bit of halt register @off goes to 0 (clock running) within @ms. */
static bool q20_fb_runs(u32 off, u32 bit, int ms)
{
	int i;

	for (i = 0; i < ms * 10; i++) {
		if (!(mm_r(off) & bit))
			return true;
		udelay(100);
	}
	return false;
}

static bool q20_fb_dsi_bus_on(void)
{
	return !(mm_r(MM_VEC_F) & (HALT_F_DSI1_M_P | HALT_F_DSI1_S_P));
}

static bool q20_fb_mdp_bus_on(void)
{
	return !(mm_r(MM_VEC_F) & HALT_F_MDP_P) && !(mm_r(MM_VEC_C) & BIT(10));
}

/* ---- external aborts while probing ---------------------------------------- */

/*
 * Whether TrustZone lets the normal world at the MDP SMMUs on this phone is
 * not known.  While q20_fb_guard is set a synchronous external abort skips
 * the access and an asynchronous one is ignored; both are counted.  At any
 * other time the answer is the one do_bad() gives: not handled.
 */
static int q20_fb_abort_sync(unsigned long addr, unsigned int fsr,
			     struct pt_regs *regs)
{
	if (!q20_fb_guard || user_mode(regs))
		return 1;
	q20_fb_aborted++;
	regs->ARM_pc += 4;
	return 0;
}

/*
 * An asynchronous abort is taken when aborts are next unmasked, which can be
 * at the return to user space long after the access.  For two seconds after
 * a guarded access it is put down to that access, whatever was running.
 */
static int q20_fb_abort_async(unsigned long addr, unsigned int fsr,
			      struct pt_regs *regs)
{
	if (!q20_fb_guard &&
	    !(q20_fb_guard_until && time_before(jiffies, q20_fb_guard_until)))
		return 1;
	q20_fb_aborted++;
	return 0;
}

static u32 q20_fb_guarded_read(void __iomem *p, bool *bad)
{
	u32 v;
	int before = q20_fb_aborted;

	q20_fb_guard = 1;
	barrier();
	v = readl_relaxed(p);
	mb();
	udelay(20);
	q20_fb_guard_until = jiffies + 2 * HZ;
	q20_fb_guard = 0;
	if (q20_fb_aborted != before) {
		*bad = true;
		return 0xdeadabcd;
	}
	return v;
}

static void q20_fb_guarded_write(u32 v, void __iomem *p, bool *bad)
{
	int before = q20_fb_aborted;

	q20_fb_guard = 1;
	barrier();
	writel_relaxed(v, p);
	mb();
	udelay(20);
	q20_fb_guard_until = jiffies + 2 * HZ;
	q20_fb_guard = 0;
	if (q20_fb_aborted != before)
		*bad = true;
}

/* ---- memory ---------------------------------------------------------------- */

/*
 * 2^order pages, used only through a write-combining mapping: MDP and the
 * DSI host read them by physical address, and there is no cache to flush
 * before every frame.  The cached linear mapping is flushed once and not
 * used again.
 */
static int q20_fb_buf_alloc(struct q20_fb_buf *b, int order)
{
	struct page **list;
	int i, n = 1 << order;

	b->pages = alloc_pages(GFP_KERNEL | __GFP_NOWARN, order);
	if (!b->pages)
		return -ENOMEM;
	list = kmalloc(n * sizeof(*list), GFP_KERNEL);
	if (!list)
		goto fail;
	for (i = 0; i < n; i++)
		list[i] = b->pages + i;
	b->virt = vmap(list, n, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
	kfree(list);
	if (!b->virt)
		goto fail;
	b->phys = page_to_phys(b->pages);
	dmac_flush_range(page_address(b->pages),
			 page_address(b->pages) + (PAGE_SIZE << order));
	outer_flush_range(b->phys, b->phys + (PAGE_SIZE << order));
	memset(b->virt, 0, PAGE_SIZE << order);
	return 0;
fail:
	__free_pages(b->pages, order);
	b->pages = NULL;
	return -ENOMEM;
}

static noinline int __init q20_fb_map(void)
{
	struct q20_fb_dev *q = &q20fb;

	q->mmcc = ioremap(Q20_MMCC_PHYS, 0x1000);
	q->dsi = ioremap(Q20_DSI1_PHYS, 0x1000);
	q->mdp = ioremap(Q20_MDP_PHYS, Q20_MDP_SIZE);
	q->sfpb = ioremap(Q20_SFPB_PHYS, 0x1000);
	q->tlmm = ioremap(Q20_TLMM_GPIO_PHYS, 0x1000);
	q->gcc = ioremap(Q20_GCC_PHYS, 0x1000);
	q->smmu[0] = ioremap(Q20_SMMU_MDP0_PHYS, Q20_SMMU_SIZE);
	q->smmu[1] = ioremap(Q20_SMMU_MDP1_PHYS, Q20_SMMU_SIZE);
	if (!q->mmcc || !q->dsi || !q->mdp || !q->sfpb || !q->tlmm ||
	    !q->gcc || !q->smmu[0] || !q->smmu[1])
		return -ENOMEM;
	return 0;
}

/*
 * TLMM 97 is the line BB10's panel code calls the reset.  Its own "is the
 * panel on" test says OFF when the line is low,
 * and its power-down ends with the line low and the LM3585 bias off.  The
 * device was handed over with the line low (IN_OUT 0) and with
 * MDP and DSI powered down, which is that state: nothing this file sends can
 * then show a picture, because the bias and the backlight need I2C.
 * Returns true when the line is high.
 */
static bool q20_fb_reset_line(const char *who)
{
	struct q20_fb_dev *q = &q20fb;
	u32 cfg = readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_LCD_RESET));
	u32 io = readl_relaxed(q->tlmm + TLMM_IN_OUT(Q20_GPIO_LCD_RESET));

	if (io & 1)
		pr_info("%s: panel reset line (TLMM 97) is HIGH (CFG 0x%x IN_OUT 0x%x): the panel is out of reset\n",
			who, cfg, io);
	else
		pr_warn("%s: panel reset line (TLMM 97) is LOW (CFG 0x%x IN_OUT 0x%x): by BB10's own test the panel is OFF (reset held, bias off). Was the screen lit at the handoff?\n",
			who, cfg, io);
	return io & 1;
}

/* ---- step: snap ------------------------------------------------------------- */

struct q20_fb_range { u32 first, last; };

static void q20_fb_dump(const char *what, void __iomem *base, u32 phys,
			const struct q20_fb_range *r, int n)
{
	int i;
	u32 o;

	for (i = 0; i < n; i++)
		for (o = r[i].first; o <= r[i].last; o += 4)
			pr_info("R %s 0x%08x 0x%08x\n", what, phys + o,
				readl_relaxed(base + o));
}

static const struct q20_fb_range q20_snap_mmcc[] = {
	{ 0x008, 0x008 }, { 0x018, 0x018 }, { 0x038, 0x038 }, { 0x04C, 0x05C },
	{ 0x090, 0x090 }, { 0x0B0, 0x0B0 }, { 0x0C0, 0x0D0 }, { 0x11C, 0x11C },
	{ 0x130, 0x138 }, { 0x16C, 0x16C }, { 0x190, 0x190 }, { 0x1C8, 0x1E8 },
	{ 0x208, 0x210 }, { 0x31C, 0x334 },
};
static const struct q20_fb_range q20_snap_dsi[] = {
	{ 0x000, 0x00C }, { 0x01C, 0x01C }, { 0x038, 0x048 }, { 0x054, 0x068 },
	{ 0x080, 0x080 }, { 0x0A8, 0x0B0 }, { 0x0BC, 0x0C0 }, { 0x0C8, 0x0C8 },
	{ 0x108, 0x10C }, { 0x118, 0x118 },
	{ 0x200, 0x24C }, { 0x280, 0x280 },
	{ 0x300, 0x318 }, { 0x340, 0x358 }, { 0x380, 0x398 }, { 0x3C0, 0x3D8 },
	{ 0x400, 0x418 }, { 0x440, 0x488 }, { 0x4B0, 0x4B0 }, { 0x500, 0x510 },
	{ 0x550, 0x550 },
};
static const struct q20_fb_range q20_snap_mdp[] = {
	{ 0x00000, 0x00000 }, { 0x00010, 0x00018 }, { 0x00038, 0x0003C }, { 0x0004C, 0x00054 },
	{ 0x000A0, 0x000A4 }, { 0x000C0, 0x000C4 }, { 0x00100, 0x00100 },
	{ 0x00118, 0x00118 }, { 0x00128, 0x00128 }, { 0x00200, 0x00200 },
	{ 0x0020C, 0x00210 }, { 0x0021C, 0x0021C },
	{ 0x10004, 0x10014 }, { 0x100FC, 0x1010C },
	{ 0x20000, 0x20010 }, { 0x20040, 0x20040 }, { 0x20050, 0x20060 },
	{ 0x30000, 0x30010 }, { 0x30040, 0x30040 }, { 0x30050, 0x30060 },
	{ 0x40000, 0x40010 }, { 0x40040, 0x40040 }, { 0x40050, 0x40060 },
	{ 0x50000, 0x50010 }, { 0x50040, 0x50040 }, { 0x50050, 0x50060 },
	{ 0x90000, 0x90010 }, { 0x91004, 0x91004 },
};

static int q20_fb_step_snap(void)
{
	struct q20_fb_dev *q = &q20fb;

	q20_fb_dump("MMCC", q->mmcc, Q20_MMCC_PHYS, q20_snap_mmcc,
		    ARRAY_SIZE(q20_snap_mmcc));
	pr_info("R GCC BB_PLL_ENA_SC0 0x%08x BB_PLL8_STATUS 0x%08x\n",
		readl_relaxed(q->gcc + GCC_BB_PLL_ENA_SC0),
		readl_relaxed(q->gcc + GCC_BB_PLL8_STATUS));
	pr_info("R TLMM GPIO_CFG0 0x%x IN_OUT0 0x%x GPIO_CFG97 0x%x IN_OUT97 0x%x\n",
		readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_TE)),
		readl_relaxed(q->tlmm + TLMM_IN_OUT(Q20_GPIO_TE)),
		readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_LCD_RESET)),
		readl_relaxed(q->tlmm + TLMM_IN_OUT(Q20_GPIO_LCD_RESET)));
	q20_fb_reset_line("snap");
	if (q20_fb_dsi_bus_on())
		q20_fb_dump("DSI", q->dsi, Q20_DSI1_PHYS, q20_snap_dsi,
			    ARRAY_SIZE(q20_snap_dsi));
	else
		pr_info("snap: the DSI1 bus clocks are off, DSI not read\n");
	if (q20_fb_mdp_bus_on())
		q20_fb_dump("MDP", q->mdp, Q20_MDP_PHYS, q20_snap_mdp,
			    ARRAY_SIZE(q20_snap_mdp));
	else
		pr_info("snap: the MDP bus or core clock is off, MDP not read\n");
	return 0;
}

/* ---- step: clk --------------------------------------------------------------- */

/*
 * The MDP core clock.  BB10 leaves it programmed and gated: on the device
 * MDP_CC 0x80ff0880 (second bank, dual edge, M/N counter off, root and
 * branch off), MDP_MD1 0x1fa (M 1, N 5), MDP_NS 0x003ec002 (second bank:
 * ~(N-M) 0xfb, source 2 = PLL8) = 384 MHz / 5 = 76.8 MHz.  Root and branch
 * alone do not start it (tried on the device): with M/N
 * programmed the counter has to be enabled too, as rcg_clk_enable() does.
 * If that does not start it either, the first bank is programmed for the
 * same rate from scratch and selected.
 */
static int q20_fb_mdp_core_clk(void)
{
	u32 cc = mm_r(MM_MDP_CC), cc0 = cc;
	u32 ns = mm_r(MM_MDP_NS);
	bool bank1 = cc & BIT(11);
	u32 md = mm_r(bank1 ? MM_MDP_MD1 : MM_MDP_MD0);
	u32 src = bank1 ? (ns & 7) : ((ns >> 3) & 7);

	pr_info("clk: mdp core as found: MDP_CC 0x%08x MD0 0x%x MD1 0x%x NS 0x%08x (bank %d, source %u, md 0x%x), halt %d\n",
		cc, mm_r(MM_MDP_MD0), mm_r(MM_MDP_MD1), ns, bank1, src, md,
		!!(mm_r(MM_VEC_C) & BIT(10)));
	if (!(mm_r(MM_VEC_C) & BIT(10))) {
		pr_info("clk: mdp core clock already runs\n");
		return 0;
	}
	if (src == MM_SRC_PLL8 && md) {
		cc |= bank1 ? BIT(5) : BIT(8);
		mm_w(cc, MM_MDP_CC);
		cc |= BIT(2);
		mm_w(cc, MM_MDP_CC);
		cc |= BIT(0);
		mm_w(cc, MM_MDP_CC);
		if (q20_fb_runs(MM_VEC_C, BIT(10), 20)) {
			pr_info("clk: mdp core runs as BB10 programmed it: MDP_CC 0x%08x -> 0x%08x\n",
				cc0, mm_r(MM_MDP_CC));
			return 0;
		}
		pr_warn("clk: mdp core still halted with MDP_CC 0x%08x (VEC_C 0x%08x): programming bank 0\n",
			mm_r(MM_MDP_CC), mm_r(MM_VEC_C));
	} else {
		pr_warn("clk: mdp core is not on PLL8 with M/N as expected: programming bank 0\n");
	}

	/* F_MDP(76800000, pll8, 1, 5) in the first bank, then select it. */
	cc = mm_r(MM_MDP_CC) & ~(BIT(0) | BIT(2));
	mm_w(cc, MM_MDP_CC);
	mm_w(0x1FA, MM_MDP_MD0);
	ns = mm_r(MM_MDP_NS);
	ns &= ~((0xffu << 22) | (7u << 3));
	ns |= (0xFBu << 22) | (MM_SRC_PLL8 << 3);
	mm_w(ns, MM_MDP_NS);
	cc &= ~(BIT(11) | (3u << 9) | BIT(8));
	cc |= (2u << 9) | BIT(8);
	mm_w(cc, MM_MDP_CC);
	cc |= BIT(2);
	mm_w(cc, MM_MDP_CC);
	cc |= BIT(0);
	mm_w(cc, MM_MDP_CC);
	if (q20_fb_runs(MM_VEC_C, BIT(10), 20)) {
		pr_info("clk: mdp core runs on bank 0: MDP_CC 0x%08x MD0 0x%x NS 0x%08x\n",
			mm_r(MM_MDP_CC), mm_r(MM_MDP_MD0), mm_r(MM_MDP_NS));
		return 0;
	}
	pr_err("clk: mdp core clock does not start: MDP_CC 0x%08x NS 0x%08x VEC_C 0x%08x\n",
	       mm_r(MM_MDP_CC), mm_r(MM_MDP_NS), mm_r(MM_VEC_C));
	return -EIO;
}

static int q20_fb_step_clk(void)
{
	struct q20_fb_dev *q = &q20fb;
	u32 ahb0 = mm_r(MM_AHB_EN), vf0 = mm_r(MM_VEC_F), vf, v, gfs;
	u32 ena, st, rc0, ra0, rx0;
	int rc;

	mm_w(ahb0 | AHB_DSI1_M | AHB_DSI1_S | AHB_MDP | AHB_AMP, MM_AHB_EN);
	q20_fb_runs(MM_VEC_F, HALT_F_DSI1_M_P | HALT_F_DSI1_S_P |
		    HALT_F_MDP_P | HALT_F_AMP_P, 5);
	vf = mm_r(MM_VEC_F);
	pr_info("clk: AHB_EN 0x%08x -> 0x%08x, VEC_F 0x%08x -> 0x%08x (halted: dsi1_m %d dsi1_s %d mdp %d amp %d)\n",
		ahb0, mm_r(MM_AHB_EN), vf0, vf, !!(vf & HALT_F_DSI1_M_P),
		!!(vf & HALT_F_DSI1_S_P), !!(vf & HALT_F_MDP_P),
		!!(vf & HALT_F_AMP_P));
	if (vf & (HALT_F_DSI1_M_P | HALT_F_DSI1_S_P | HALT_F_MDP_P)) {
		pr_err("clk: a bus clock does not start: the multimedia AHB is not clocked\n");
		return -EIO;
	}

	ena = readl_relaxed(q->gcc + GCC_BB_PLL_ENA_SC0);
	if (!(ena & GCC_PLL8_VOTE)) {
		writel_relaxed(ena | GCC_PLL8_VOTE, q->gcc + GCC_BB_PLL_ENA_SC0);
		mb();
		udelay(200);
		pr_info("clk: PLL8 had no apps vote (BB_PLL_ENA_SC0 0x%x): voted\n", ena);
	}
	st = readl_relaxed(q->gcc + GCC_BB_PLL8_STATUS);
	pr_info("clk: PLL8 vote 0x%x status 0x%x (%s)\n",
		readl_relaxed(q->gcc + GCC_BB_PLL_ENA_SC0), st,
		(st & GCC_PLL8_ACTIVE) ? "active" : "NOT active");
	if (!(st & GCC_PLL8_ACTIVE))
		return -EIO;

	/*
	 * footswitch_enable() of footswitch-8x60.c: the domain's clocks on,
	 * its resets asserted, the rail on, the clamp off, the resets off.
	 * Both clocks start with the domain off (seen on the device).
	 */
	v = mm_r(MM_MAXI_EN);
	mm_w(v | BIT(23), MM_MAXI_EN);
	if (!q20_fb_runs(MM_VEC_E, BIT(8), 10)) {
		/*
		 * mdp_axi hangs off the multimedia fabric clock, which only
		 * the RPM switches.  Without it MDP cannot fetch a frame.
		 */
		pr_err("clk: mdp_axi does not start: MAXI_EN 0x%08x -> 0x%08x, VEC_E 0x%08x. The multimedia AXI fabric is not clocked (RPM vote)\n",
		       v, mm_r(MM_MAXI_EN), mm_r(MM_VEC_E));
		return -EIO;
	}
	pr_info("clk: mdp_axi runs: MAXI_EN 0x%08x -> 0x%08x, VEC_E 0x%08x\n",
		v, mm_r(MM_MAXI_EN), mm_r(MM_VEC_E));

	rc = q20_fb_mdp_core_clk();
	if (rc)
		return rc;

	gfs = mm_r(MM_MDP_GFS_CTL);
	rc0 = mm_r(MM_SW_RESET_CORE);
	ra0 = mm_r(MM_SW_RESET_AHB);
	rx0 = mm_r(MM_SW_RESET_AXI);
	pr_info("clk: as found: MDP_GFS_CTL 0x%x (footswitch %s, clamp %s), SW_RESET_CORE 0x%08x (mdp %d dsi1 %d amp %d) AHB 0x%08x (mdp %d dsi1 %d) AXI 0x%08x (mdp %d)\n",
		gfs, (gfs & GFS_ENABLE) ? "on" : "OFF", (gfs & GFS_CLAMP) ? "ON" : "off",
		rc0, !!(rc0 & RST_CORE_MDP), !!(rc0 & RST_CORE_DSI1), !!(rc0 & RST_CORE_AMP),
		ra0, !!(ra0 & RST_AHB_MDP), !!(ra0 & RST_AHB_DSI1),
		rx0, !!(rx0 & RST_AXI_MDP));
	if (!(gfs & GFS_ENABLE) || (gfs & GFS_CLAMP)) {
		mm_w(mm_r(MM_SW_RESET_CORE) | RST_CORE_MDP, MM_SW_RESET_CORE);
		mm_w(mm_r(MM_SW_RESET_AHB) | RST_AHB_MDP, MM_SW_RESET_AHB);
		mm_w(mm_r(MM_SW_RESET_AXI) | RST_AXI_MDP, MM_SW_RESET_AXI);
		udelay(10);
		gfs |= GFS_ENABLE;
		mm_w(gfs, MM_MDP_GFS_CTL);
		udelay(20);
		gfs &= ~GFS_CLAMP;
		mm_w(gfs, MM_MDP_GFS_CTL);
		udelay(10);
		pr_info("clk: MDP power domain switched on: MDP_GFS_CTL 0x%x\n",
			mm_r(MM_MDP_GFS_CTL));
	}
	/* The MDP resets, and those of DSI1 other than its core's (step dsi). */
	mm_w(mm_r(MM_SW_RESET_AXI) & ~RST_AXI_MDP, MM_SW_RESET_AXI);
	mm_w(mm_r(MM_SW_RESET_AHB) & ~(RST_AHB_MDP | RST_AHB_DSI1), MM_SW_RESET_AHB);
	mm_w(mm_r(MM_SW_RESET_CORE) & ~(RST_CORE_MDP | RST_CORE_AMP), MM_SW_RESET_CORE);
	udelay(50);
	gfs = mm_r(MM_MDP_GFS_CTL);
	pr_info("clk: now: MDP_GFS_CTL 0x%x, SW_RESET_CORE 0x%08x -> 0x%08x AHB 0x%08x -> 0x%08x AXI 0x%08x -> 0x%08x, VEC_C 0x%08x VEC_E 0x%08x\n",
		gfs, rc0, mm_r(MM_SW_RESET_CORE), ra0, mm_r(MM_SW_RESET_AHB),
		rx0, mm_r(MM_SW_RESET_AXI), mm_r(MM_VEC_C), mm_r(MM_VEC_E));
	if (!(gfs & GFS_ENABLE) || (gfs & GFS_CLAMP) ||
	    (mm_r(MM_SW_RESET_CORE) & RST_CORE_MDP) ||
	    (mm_r(MM_SW_RESET_AHB) & (RST_AHB_MDP | RST_AHB_DSI1)) ||
	    (mm_r(MM_SW_RESET_AXI) & RST_AXI_MDP)) {
		pr_err("clk: the MDP power domain or a reset does not follow the write\n");
		return -EIO;
	}
	if (!q20_fb_runs(MM_VEC_C, BIT(10), 10) || !q20_fb_runs(MM_VEC_E, BIT(8), 10)) {
		pr_err("clk: an MDP clock stopped when the domain came up: VEC_C 0x%08x VEC_E 0x%08x\n",
		       mm_r(MM_VEC_C), mm_r(MM_VEC_E));
		return -EIO;
	}

	v = mm_r(MM_MDP_LUT_CC);
	mm_w(v | BIT(0), MM_MDP_LUT_CC);
	pr_info("clk: lut_mdp: MDP_LUT_CC 0x%08x -> 0x%08x, %s\n", v,
		mm_r(MM_MDP_LUT_CC),
		q20_fb_runs(MM_VEC_I, BIT(13), 10) ? "runs" : "HALTED (not needed for a frame)");

	q->mdp_version = mdp_r(MDP_VERSION);
	pr_info("clk: MDP version 0x%08x, DISP_INTF_SEL 0x%x, DSI_CTRL 0x%08x\n",
		q->mdp_version, mdp_r(MDP_DISP_INTF_SEL), dsi_r(DSI_CTRL));
	if (!q->mdp_version) {
		pr_err("clk: MDP reads 0 with its clocks, power domain and resets reported right\n");
		return -EIO;
	}
	q20_fb_reset_line("clk");
	q->clk_ready = true;
	return 0;
}

/* ---- step: smmu --------------------------------------------------------------- */

static int q20_fb_smmu(bool fix)
{
	struct q20_fb_dev *q = &q20fb;
	static const char * const name[2] = { "mdp0", "mdp1" };
	u32 ahb = mm_r(MM_AHB_EN);
	bool bad = false;
	int i, c, on = 0;

	if (mm_r(MM_VEC_E) & BIT(8)) {
		pr_err("smmu: mdp_axi is not running (step clk first)\n");
		return -EIO;
	}
	if (!(ahb & AHB_SMMU))
		mm_w(ahb | AHB_SMMU, MM_AHB_EN);
	if (!q20_fb_runs(MM_VEC_F, HALT_F_SMMU_P, 5)) {
		pr_err("smmu: smmu_p does not start: AHB_EN 0x%08x VEC_F 0x%08x; SMMUs not read\n",
		       mm_r(MM_AHB_EN), mm_r(MM_VEC_F));
		return -EIO;
	}
	pr_info("smmu: smmu_p runs (AHB_EN 0x%08x -> 0x%08x)\n", ahb, mm_r(MM_AHB_EN));

	for (i = 0; i < 2 && !bad; i++) {
		void __iomem *b = q->smmu[i];
		u32 idr = q20_fb_guarded_read(b + SMMU_IDR, &bad);

		if (bad)
			break;
		pr_info("smmu: %s IDR 0x%08x REV 0x%08x CR 0x%08x ESR 0x%08x M2VCBR[0..3] 0x%08x 0x%08x 0x%08x 0x%08x\n",
			name[i], idr, q20_fb_guarded_read(b + SMMU_REV, &bad),
			q20_fb_guarded_read(b + SMMU_CR, &bad),
			q20_fb_guarded_read(b + SMMU_ESR, &bad),
			q20_fb_guarded_read(b + SMMU_M2VCBR(0), &bad),
			q20_fb_guarded_read(b + SMMU_M2VCBR(1), &bad),
			q20_fb_guarded_read(b + SMMU_M2VCBR(2), &bad),
			q20_fb_guarded_read(b + SMMU_M2VCBR(3), &bad));
		for (c = 0; c < 2 && !bad; c++) {
			u32 sctlr = q20_fb_guarded_read(b + SMMU_CTX(c) + SMMU_SCTLR, &bad);

			pr_info("smmu: %s ctx %d SCTLR 0x%08x TTBR0 0x%08x TTBCR 0x%08x FSR 0x%08x CBACR 0x%08x%s\n",
				name[i], c, sctlr,
				q20_fb_guarded_read(b + SMMU_CTX(c) + SMMU_TTBR0, &bad),
				q20_fb_guarded_read(b + SMMU_CTX(c) + SMMU_TTBCR, &bad),
				q20_fb_guarded_read(b + SMMU_CTX(c) + SMMU_FSR, &bad),
				q20_fb_guarded_read(b + SMMU_CBACR(c), &bad),
				(sctlr & SMMU_SCTLR_M) ? " TRANSLATION ON" : "");
			if (bad || !(sctlr & SMMU_SCTLR_M))
				continue;
			on++;
			if (!fix)
				continue;
			q20_fb_guarded_write(sctlr & ~SMMU_SCTLR_M,
					     b + SMMU_CTX(c) + SMMU_SCTLR, &bad);
			pr_info("smmu: %s ctx %d translation switched off: SCTLR 0x%08x -> 0x%08x\n",
				name[i], c, sctlr,
				q20_fb_guarded_read(b + SMMU_CTX(c) + SMMU_SCTLR, &bad));
		}
	}
	if (bad) {
		pr_err("smmu: external abort while reading (%d so far): the normal world may not touch the MDP SMMUs here. State unknown, nothing more written\n",
		       q20_fb_aborted);
		return -EACCES;
	}
	pr_info("smmu: %d context(s) had translation on%s\n", on,
		on ? (fix ? ", now off" : ", left on (read only)") : ": frames are fetched by physical address");
	return 0;
}

static int q20_fb_step_smmu(void) { return q20_fb_smmu(true); }
static int q20_fb_step_smmu_ro(void) { return q20_fb_smmu(false); }

/* ---- DSI ---------------------------------------------------------------------- */

struct q20_dsi_phy {
	u8 regulator[5];
	u8 timing[12];
	u8 ctrl[4];
	u8 strength[3];
	u8 pll[20];
	u8 clk_pre;
};

/*
 * The registers BB10's DSI code writes for these bit clocks, with
 * the three middle regulator values and pll[4], pll[15] from this tree's
 * panels (the device reads 0x0a, 0x04, 0x00, 0x02 there with the PHY down).
 */
static const struct q20_dsi_phy q20_phy_474 = {
	.regulator = { 0x03, 0x0a, 0x04, 0x00, 0x20 },
	.timing = { 0x85, 0x1e, 0x14, 0x00, 0x43, 0x4c, 0x18, 0x21,
		    0x22, 0x03, 0x04, 0xa0 },
	.ctrl = { 0x5f, 0x00, 0x00, 0x10 },
	.strength = { 0xff, 0x00, 0x06 },
	.pll = { 0x00, 0xd9, 0x71, 0xda, 0x00, 0x40, 0x03, 0x62,
		 0x01, 0x0f, 0x03, 0x00, 0x00, 0x00, 0x00, 0x02,
		 0x00, 0x20, 0x00, 0x01 },
	.clk_pre = 0x1c,
};
static const struct q20_dsi_phy q20_phy_431 = {
	.regulator = { 0x03, 0x0a, 0x04, 0x00, 0x20 },
	.timing = { 0x7b, 0x1b, 0x12, 0x00, 0x40, 0x49, 0x17, 0x1e,
		    0x1e, 0x03, 0x04, 0xa0 },
	.ctrl = { 0x5f, 0x00, 0x00, 0x10 },
	.strength = { 0xff, 0x00, 0x06 },
	.pll = { 0x00, 0xae, 0x71, 0xda, 0x00, 0x40, 0x03, 0x62,
		 0x01, 0x0f, 0x03, 0x00, 0x00, 0x00, 0x00, 0x02,
		 0x00, 0x20, 0x00, 0x01 },
	.clk_pre = 0x1b,
};

static void q20_fb_dsi_ack_errors(bool log)
{
	struct q20_fb_dev *q = &q20fb;
	u32 v;

	v = dsi_r(DSI_ACK_ERR_STATUS);
	if (v) {
		dsi_w(v, DSI_ACK_ERR_STATUS);
		dsi_w(~v, DSI_ACK_ERR_STATUS);	/* as mipi_dsi_ack_err_status() */
		q->err_ack = v;
	}
	v = dsi_r(DSI_TIMEOUT_STATUS);
	if (v & 0x0111) {
		dsi_w(v, DSI_TIMEOUT_STATUS);
		q->err_timeout = v;
	}
	v = dsi_r(DSI_FIFO_STATUS);
	if (v & 0x44444489) {
		dsi_w(v, DSI_FIFO_STATUS);
		q->err_fifo = v;
	}
	v = dsi_r(DSI_STATUS);
	if (v & 0x80000000) {
		dsi_w(v, DSI_STATUS);
		q->err_status = v;
	}
	v = dsi_r(DSI_DLN0_PHY_ERR);
	if (v & 0x011111) {
		dsi_w(v, DSI_DLN0_PHY_ERR);
		q->err_dln0 = v;
	}
	if (log)
		pr_info("dsi: errors seen so far: ack 0x%x timeout 0x%x fifo 0x%x status 0x%x dln0 0x%x; now STATUS 0x%08x FIFO 0x%08x INT 0x%08x\n",
			q->err_ack, q->err_timeout, q->err_fifo, q->err_status,
			q->err_dln0, dsi_r(DSI_STATUS), dsi_r(DSI_FIFO_STATUS),
			dsi_r(DSI_INT_CTRL));
}

/* More than 5000 interrupts of one source in a second: mask it for good. */
static bool q20_fb_storm(int irq, const char *what)
{
	struct q20_fb_dev *q = &q20fb;

	if (time_after(jiffies, q->burst_start + HZ)) {
		q->burst_start = jiffies;
		q->burst = 0;
	}
	if (++q->burst < 5000)
		return false;
	q->irq_storm = true;
	disable_irq_nosync(irq);
	pr_err("%s interrupt storm: interrupt disabled\n", what);
	return true;
}

#define DSI_INT_MASKS	(DSI_INT_DMA_MASK | DSI_INT_MDP_MASK | DSI_INT_ERROR_MASK | BIT(17))
#define DSI_INT_STATS	(DSI_INT_DMA_DONE | DSI_INT_MDP_DONE | DSI_INT_ERROR | BIT(16))

/*
 * "MDP done" is unmasked by a frame kick and masked again here, as
 * mipi_dsi_isr() does with DSI_MDP_TERM: on the device a host left busy
 * raised it 76 times a second (the time 720x720 pixels take at the pixel
 * clock) with no frame kicked.
 */
static irqreturn_t q20_fb_dsi_isr(int irq, void *data)
{
	struct q20_fb_dev *q = &q20fb;
	u32 st, keep;

	spin_lock(&q->irq_lock);
	st = dsi_r(DSI_INT_CTRL);
	keep = st & DSI_INT_MASKS;
	if (st & DSI_INT_MDP_DONE) {
		q->n_dsi_mdp++;
		if (!q->frame_pending)
			q->n_dsi_stray++;
		q->frame_pending = false;
		keep &= ~DSI_INT_MDP_MASK;
	}
	dsi_w((st & DSI_INT_STATS) | keep, DSI_INT_CTRL);
	spin_unlock(&q->irq_lock);
	q->n_dsi_irq++;
	q->last_dsi_st = st;
	if (st & DSI_INT_ERROR) {
		q->n_dsi_err++;
		q20_fb_dsi_ack_errors(false);
	}
	if (st & DSI_INT_DMA_DONE)
		q->n_dsi_dma++;
	if (q20_fb_storm(irq, "DSI")) {
		dsi_w(0, DSI_INT_CTRL);
		q->dsi_irq_on = false;
	}
	wake_up(&q->wq);
	return IRQ_HANDLED;
}

/* Unmask or mask "MDP done" without acknowledging anything. */
static void q20_fb_dsi_mdp_mask(bool on)
{
	struct q20_fb_dev *q = &q20fb;
	unsigned long flags;
	u32 v;

	spin_lock_irqsave(&q->irq_lock, flags);
	v = dsi_r(DSI_INT_CTRL) & DSI_INT_MASKS;
	if (on && q->dsi_irq_on)
		v |= DSI_INT_MDP_MASK;
	else
		v &= ~DSI_INT_MDP_MASK;
	q->frame_pending = on;
	dsi_w(v, DSI_INT_CTRL);
	spin_unlock_irqrestore(&q->irq_lock, flags);
}

static bool q20_fb_dsi_lanes_in_ulps(u32 status, u32 ctrl)
{
	return (ctrl & DSI_ULPS_REQUEST) ||
	       (status & DSI_ULPS_NOT_ACTIVE) != DSI_ULPS_NOT_ACTIVE;
}

/*
 * Take the two data lanes and the clock lane out of ULPS, in the order and
 * with the values that worked from the shell on the device: clear the lane
 * errors, raise "exit" next to the standing request, drop the request, drop
 * "exit", 2 ms after each.  Runs only when the lanes are in ULPS.  The link
 * clocks must run and the host must be enabled (the end of the dsi step).
 * 0: the lanes are (now) out of ULPS.  -EIO: they are still in it.
 */
static int q20_fb_dsi_ulps_exit(const char *who)
{
	struct q20_fb_dev *q = &q20fb;
	u32 st0 = dsi_r(DSI_LANE_STATUS), c0 = dsi_r(DSI_LANE_CTRL);
	u32 keep = c0 & ~(DSI_ULPS_REQUEST | DSI_ULPS_EXIT);
	u32 st1, c1;

	if (!q20_fb_dsi_lanes_in_ulps(st0, c0)) {
		q->ulps_fail_run = 0;
		return 0;
	}
	dsi_w(0x00011111, DSI_DLN0_PHY_ERR);
	dsi_w(keep | DSI_ULPS_REQUEST | DSI_ULPS_EXIT, DSI_LANE_CTRL);
	usleep_range(2000, 2500);
	dsi_w(keep | DSI_ULPS_EXIT, DSI_LANE_CTRL);
	usleep_range(2000, 2500);
	dsi_w(keep, DSI_LANE_CTRL);
	usleep_range(2000, 2500);
	st1 = dsi_r(DSI_LANE_STATUS);
	c1 = dsi_r(DSI_LANE_CTRL);
	if (q20_fb_dsi_lanes_in_ulps(st1, c1)) {
		q->ulps_exit_fail++;
		/* the refresh comes here ten times a second */
		if (q->ulps_fail_run++ < 3)
			pr_err("%s: ulps-exit: FAILED: LANE_STATUS 0x%08x -> 0x%08x, LANE_CTRL 0x%08x -> 0x%08x: lanes still in ULPS (want 0x%x set in LANE_STATUS); DLN0_PHY_ERR 0x%x%s\n",
			       who, st0, st1, c0, c1, (u32)DSI_ULPS_NOT_ACTIVE,
			       dsi_r(DSI_DLN0_PHY_ERR),
			       q->ulps_fail_run == 3 ? "; not logged again until it works" : "");
		return -EIO;
	}
	q->ulps_exit_ok++;
	q->ulps_fail_run = 0;
	pr_info("%s: ulps-exit: LANE_STATUS 0x%08x -> 0x%08x, LANE_CTRL 0x%08x -> 0x%08x: lanes out of ULPS\n",
		who, st0, st1, c0, c1);
	return 0;
}

/*
 * Before a frame or a command: lanes in ULPS carry nothing, and the host
 * still says "done".  Warn and try to leave it; the caller goes on either
 * way.
 */
static void q20_fb_dsi_ulps_guard(const char *who)
{
	struct q20_fb_dev *q = &q20fb;
	u32 st = dsi_r(DSI_LANE_STATUS), ctrl = dsi_r(DSI_LANE_CTRL);

	if (!q20_fb_dsi_lanes_in_ulps(st, ctrl))
		return;
	if (q->ulps_fail_run < 3)
		pr_warn("%s: the DSI lanes are in ULPS (LANE_STATUS 0x%08x LANE_CTRL 0x%08x): the panel would receive nothing. Trying ulps-exit\n",
			who, st, ctrl);
	q20_fb_dsi_ulps_exit(who);
}

/*
 * DSI_STATUS b0 command engine, b1 command DMA, b2 MDP stream, b3 video
 * engine.  A command sent while pixels are going out collides with them
 * (mipi_dsi_cmds_rx() waits for MDP first): on the device a read sent that
 * way failed with FIFO errors and the host never became idle again.
 */
static int q20_fb_dsi_wait_idle(const char *who, int ms)
{
	unsigned long end = jiffies + msecs_to_jiffies(ms);
	u32 st;

	for (;;) {
		st = dsi_r(DSI_STATUS);
		if (!(st & 0xf))
			return 0;
		if (!time_before(jiffies, end))
			break;
		usleep_range(500, 700);
	}
	pr_err("%s: the DSI host is busy: STATUS 0x%08x (cmd engine %d, cmd DMA %d, MDP stream %d, video %d) FIFO 0x%08x INT 0x%08x. Run dsi+mdp to reset it\n",
	       who, st, st & 1, !!(st & 2), !!(st & 4), !!(st & 8),
	       dsi_r(DSI_FIFO_STATUS), dsi_r(DSI_INT_CTRL));
	return -EBUSY;
}

/* Wait for the command DMA to finish.  0, or -ETIMEDOUT. */
static int q20_fb_dsi_wait_dma(unsigned int before)
{
	struct q20_fb_dev *q = &q20fb;
	unsigned long end = jiffies + msecs_to_jiffies(200);

	if (q->dsi_irq_on) {
		if (wait_event_timeout(q->wq, q->n_dsi_dma != before,
				       msecs_to_jiffies(200)))
			return 0;
		/* the interrupt may be the part that does not work */
	}
	for (;;) {
		u32 st = dsi_r(DSI_INT_CTRL);

		if (st & DSI_INT_DMA_DONE) {
			dsi_w((st & DSI_INT_MASKS) | DSI_INT_DMA_DONE, DSI_INT_CTRL);
			q->last_dsi_st = st;
			if (q->dsi_irq_on)
				pr_warn("dsi: DMA done seen by polling, not by interrupt\n");
			return 0;
		}
		if (q->dsi_irq_on || !time_before(jiffies, end))
			return -ETIMEDOUT;
		usleep_range(200, 300);
	}
}

/* One packet through the command DMA.  @hdr without the payload's padding. */
static int q20_fb_dsi_tx(u32 hdr, const u8 *payload, int plen)
{
	struct q20_fb_dev *q = &q20fb;
	u8 *b = q->cmd.virt;
	unsigned int before;
	int len = 4, rc;

	if (!q->dsi_ready)
		return -ENODEV;
	rc = q20_fb_dsi_wait_idle("dsi: command", 60);
	if (rc) {
		q->cmd_fail++;
		return rc;
	}
	q20_fb_dsi_ulps_guard("dsi: command");
	memcpy(b, &hdr, 4);
	if (hdr & DSI_HDR_LONG) {
		memcpy(b + 4, payload, plen);
		while (plen & 3)
			b[4 + plen++] = 0xff;
		len += plen;
	}
	wmb();
	before = q->n_dsi_dma;
	dsi_w(q->cmd.phys, DSI_DMA_CMD_OFFSET);
	dsi_w(len, DSI_DMA_CMD_LENGTH);
	dsi_w(1, DSI_CMD_DMA_TRIGGER);
	rc = q20_fb_dsi_wait_dma(before);
	if (rc) {
		q->cmd_fail++;
		pr_err("dsi: command 0x%08x: no DMA done in 200 ms\n", hdr);
		q20_fb_dsi_ack_errors(true);
	} else {
		q->cmd_ok++;
	}
	return rc;
}

static int q20_fb_dsi_pkt(u8 dtype, const u8 *data, int len)
{
	u32 hdr = DSI_HDR_LAST | DSI_HDR_DTYPE(dtype);

	switch (dtype) {
	case DT_GEN_LWRITE:
	case DT_DCS_LWRITE:
		return q20_fb_dsi_tx(hdr | DSI_HDR_LONG | DSI_HDR_WC(len), data, len);
	case DT_DCS_WRITE:
		return q20_fb_dsi_tx(hdr | DSI_HDR_DATA1(data[0]), NULL, 0);
	case DT_DCS_WRITE1:
	case DT_MAX_PKTSIZE:
		return q20_fb_dsi_tx(hdr | DSI_HDR_DATA1(data[0]) |
				     DSI_HDR_DATA2(data[1]), NULL, 0);
	case DT_GEN_READ1:
		return q20_fb_dsi_tx(hdr | DSI_HDR_BTA | DSI_HDR_DATA1(data[0]),
				     NULL, 0);
	}
	return -EINVAL;
}

/*
 * One byte from the panel, the way BB10 asks: Set Maximum Return Packet
 * Size, then Generic Read with one parameter.  Returns the byte, or a
 * negative error.  @raw gets DSI_RDBK_DATA0.
 */
static int q20_fb_dsi_read1(u8 reg, u32 *raw)
{
	static const u8 one[2] = { 1, 0 };
	u32 v;
	int rc;

	if (reg == 0xa1)	/* DDB: date and serial fields.  Never read. */
		return -EPERM;
	q20_fb_dsi_ack_errors(false);
	rc = q20_fb_dsi_pkt(DT_MAX_PKTSIZE, one, 2);
	if (rc)
		return rc;
	rc = q20_fb_dsi_pkt(DT_GEN_READ1, &reg, 1);
	if (rc)
		return rc;
	usleep_range(5000, 6000);
	v = dsi_r(DSI_RDBK_DATA0);
	*raw = v;
	if (!v)
		pr_info("dsi: read %02Xh: nothing came back: STATUS 0x%08x (b4 = waiting for the bus turn-around) ACK_ERR 0x%08x TIMEOUT 0x%08x FIFO 0x%08x DLN0_PHY_ERR 0x%08x\n",
			reg, dsi_r(DSI_STATUS), dsi_r(DSI_ACK_ERR_STATUS),
			dsi_r(DSI_TIMEOUT_STATUS), dsi_r(DSI_FIFO_STATUS),
			dsi_r(DSI_DLN0_PHY_ERR));
	/* mipi_dsi_cmd_dma_rx(): the first byte on the wire is the top byte */
	switch (v >> 24) {
	case 0x11:	/* generic short read response, 1 byte */
	case 0x21:	/* DCS short read response, 1 byte */
		return (v >> 16) & 0xff;
	case 0x02:	/* acknowledge and error report */
		return -EPROTO;
	}
	return -EIO;
}

/* Also the end of the dsi step. */
static int q20_fb_step_ulps_exit(void)
{
	struct q20_fb_dev *q = &q20fb;
	u32 st, ctrl;
	int rc;

	if (!q->dsi_ready) {
		pr_err("ulps-exit: the DSI host is not up (step dsi first)\n");
		return -ENODEV;
	}
	st = dsi_r(DSI_LANE_STATUS);
	ctrl = dsi_r(DSI_LANE_CTRL);
	if (!q20_fb_dsi_lanes_in_ulps(st, ctrl)) {
		pr_info("ulps-exit: not in ULPS: LANE_STATUS 0x%08x LANE_CTRL 0x%08x, nothing written\n",
			st, ctrl);
		q->ulps_fail_run = 0;
		return 0;
	}
	q->ulps_fail_run = 0;		/* a step always logs */
	rc = q20_fb_dsi_ulps_exit("dsi");
	q20_fb_dsi_ack_errors(false);	/* what the exit raised shows in stats */
	return rc;
}

static int q20_fb_step_dsi(void)
{
	struct q20_fb_dev *q = &q20fb;
	const struct q20_dsi_phy *pd = (q20_fb_rate == 431) ? &q20_phy_431 : &q20_phy_474;
	u32 v, ctrl0, fbdiv, cc, i, n;
	int rc;

	if (!q->clk_ready || !q20_fb_dsi_bus_on()) {
		pr_err("dsi: the DSI1 bus clocks are off (step clk first)\n");
		return -EIO;
	}
	ctrl0 = dsi_r(DSI_CTRL);
	pr_info("dsi: as found: CTRL 0x%08x DMA_CTRL 0x%08x MDP_CTRL 0x%08x DCS 0x%08x STREAM0 0x%08x 0x%08x TRIG 0x%x CLKOUT 0x%x EOT 0x%x PLL_CTRL_0 0x%x PLL_STATUS 0x%x\n",
		ctrl0, dsi_r(DSI_CMD_DMA_CTRL), dsi_r(DSI_CMD_MDP_CTRL),
		dsi_r(DSI_CMD_MDP_DCS), dsi_r(DSI_STREAM0_CTRL),
		dsi_r(DSI_STREAM0_TOTAL), dsi_r(DSI_TRIG_CTRL),
		dsi_r(DSI_CLKOUT_TIMING), dsi_r(DSI_EOT_PACKET),
		dsi_r(DSI_PLL_CTRL(0)), dsi_r(DSI_PLL_STATUS));
	v = dsi_r(DSI_LANE_STATUS);
	i = dsi_r(DSI_LANE_CTRL);
	pr_info("dsi: lanes as found: LANE_STATUS 0x%08x LANE_CTRL 0x%08x LANE_SWAP 0x%x DLN0_PHY_ERR 0x%x: %s\n",
		v, i, dsi_r(DSI_LANE_SWAP), dsi_r(DSI_DLN0_PHY_ERR),
		q20_fb_dsi_lanes_in_ulps(v, i) ? "in ULPS" : "not in ULPS");
	pr_info("dsi: clocks as found: DSI1_CC 0x%08x MD 0x%x NS 0x%08x, PIXEL_CC 0x%08x MD 0x%x NS 0x%08x, BYTE_CC 0x%08x NS 0x%x, ESC_CC 0x%08x NS 0x%x\n",
		mm_r(MM_DSI1_CC), mm_r(MM_DSI1_MD), mm_r(MM_DSI1_NS),
		mm_r(MM_DSI_PIXEL_CC), mm_r(MM_DSI_PIXEL_MD), mm_r(MM_DSI_PIXEL_NS),
		mm_r(MM_DSI1_BYTE_CC), mm_r(MM_DSI1_BYTE_NS),
		mm_r(MM_DSI1_ESC_CC), mm_r(MM_DSI1_ESC_NS));

	/* A second run: stop the host and the link clocks first. */
	q->dsi_ready = false;
	q->dsi_irq_on = false;
	q->frame_pending = false;
	q->video_on = false;	/* command-mode host init supersedes video mode */
	if (q->mdp_ready) {
		pr_info("dsi: MDP was set up for the old link: run the mdp step again\n");
		q->mdp_ready = false;
	}
	dsi_w(0, DSI_INT_CTRL);
	dsi_w(ctrl0 & ~7u, DSI_CTRL);
	/*
	 * The DSI1 core reset.  BB10 leaves it asserted; the registers, the
	 * PHY and the PLL work under it (device: PLL locked, byte clock ran)
	 * but the host sends nothing.  Assert it here so that every run
	 * starts from idle engines, release it once the link clocks run.
	 */
	v = mm_r(MM_SW_RESET_CORE);
	if (q20_fb_hard_reset || (v & RST_CORE_DSI1)) {
		mm_w(v | RST_CORE_DSI1, MM_SW_RESET_CORE);
		udelay(20);
	}
	mm_w(mm_r(MM_SW_RESET_AHB) & ~RST_AHB_DSI1, MM_SW_RESET_AHB);
	pr_info("dsi: SW_RESET_CORE 0x%08x -> 0x%08x (DSI1 core %s), SW_RESET_AHB 0x%08x\n",
		v, mm_r(MM_SW_RESET_CORE),
		(mm_r(MM_SW_RESET_CORE) & RST_CORE_DSI1) ? "in reset" : "NOT reset (hard_reset=0)",
		mm_r(MM_SW_RESET_AHB));
	mm_w(mm_r(MM_DSI1_ESC_CC) & ~(BIT(0) | BIT(2)), MM_DSI1_ESC_CC);
	mm_w(mm_r(MM_DSI1_BYTE_CC) & ~(BIT(0) | BIT(2)), MM_DSI1_BYTE_CC);
	mm_w(mm_r(MM_DSI_PIXEL_CC) & ~(BIT(0) | BIT(2) | BIT(5)), MM_DSI_PIXEL_CC);
	mm_w(mm_r(MM_DSI1_CC) & ~(BIT(0) | BIT(2) | BIT(5)), MM_DSI1_CC);
	dsi_w(dsi_r(DSI_PLL_CTRL(0)) & ~1u, DSI_PLL_CTRL(0));

	/* mipi_dsi_sfpb_cfg() */
	v = readl_relaxed(q->sfpb + 0x58);
	writel_relaxed(v | 0x1800, q->sfpb + 0x58);
	wmb();
	pr_info("dsi: MMSS SFPB +0x58 0x%x -> 0x%x\n", v, readl_relaxed(q->sfpb + 0x58));

	/* mipi_dsi_phy_ctrl(1) */
	dsi_w(0x50, DSI_PLL_CTRL(5));

	/* mipi_dsi_phy_init() */
	dsi_w(1, DSI_PHY_SW_RESET);
	udelay(10);
	dsi_w(0, DSI_PHY_SW_RESET);
	udelay(10);
	dsi_w(0x03, DSI_PHY_REG(0));
	dsi_w(0x01, DSI_PHY_REG(1));
	dsi_w(0x01, DSI_PHY_REG(2));
	dsi_w(0x00, DSI_PHY_REG(3));
	dsi_w(0x100, DSI_PHY_REG(4));
	dsi_w(0x04, DSI_PHY_LDO);
	for (i = 0; i < 3; i++)
		dsi_w(pd->strength[i], DSI_PHY_STRENGTH(i));
	dsi_w(q20_fb_phy_ctrl0 & 0xff, DSI_PHY_CTRL(0));
	for (i = 1; i < 4; i++)
		dsi_w(pd->ctrl[i], DSI_PHY_CTRL(i));
	for (i = 0; i < 5; i++)
		dsi_w(pd->regulator[i], DSI_PHY_REG(i));

	/* mipi_dsi_calibration() */
	dsi_w(0x03, 0x518);
	dsi_w(0x00, 0x534);
	dsi_w(0x5a, 0x53c);
	dsi_w(0x10, 0x544);
	dsi_w(0x01, 0x548);
	dsi_w(0x01, 0x538);
	dsi_w(0x01, 0x528);
	usleep_range(5000, 5500);
	dsi_w(0x00, 0x528);
	for (n = 0; n < 5000 && (dsi_r(DSI_PHY_CAL_STATUS) & 0x10); n++)
		udelay(10);
	if (dsi_r(DSI_PHY_CAL_STATUS) & 0x10)
		pr_warn("dsi: PHY regulator calibration still busy (0x%x)\n",
			dsi_r(DSI_PHY_CAL_STATUS));

	/* mipi_dsi_lane_cfg(): four data lanes, then the clock lane */
	for (i = 0; i < 4; i++) {
		dsi_w(0x80, DSI_LANE(i) + 0x00);
		dsi_w(0x45, DSI_LANE(i) + 0x04);
		dsi_w(0x00, DSI_LANE(i) + 0x08);
		dsi_w(0x00, DSI_LANE(i) + 0x0c);
		dsi_w(0x01, DSI_LANE(i) + 0x14);
		dsi_w(0x66, DSI_LANE(i) + 0x18);
	}
	dsi_w(0x40, DSI_LANE(4) + 0x00);
	dsi_w(0x67, DSI_LANE(4) + 0x04);
	dsi_w(0x00, DSI_LANE(4) + 0x08);
	dsi_w(0x00, DSI_LANE(4) + 0x0c);
	dsi_w(0x01, DSI_LANE(4) + 0x14);
	dsi_w(0x88, DSI_LANE(4) + 0x18);

	/* mipi_dsi_bist_ctrl() */
	dsi_w(0x0f, DSI_PHY_BIST(4));
	dsi_w(0x03, DSI_PHY_BIST(1));
	dsi_w(0x03, DSI_PHY_BIST(0));
	dsi_w(0x00, DSI_PHY_BIST(4));

	for (i = 1; i < 20; i++)
		dsi_w(pd->pll[i], DSI_PLL_CTRL(i));

	/*
	 * mipi_dsi_phy_pll_config(): VCO = 2 x bit clock (the 250-600 MHz
	 * band), reference 27 MHz / 27, so the feedback divider is the VCO in
	 * MHz; bit clock = VCO / 2, byte clock = VCO / 16.  PLL_CTRL_10 is the
	 * divider of the output that feeds the pixel and DSI core clocks.
	 */
	fbdiv = (q20_fb_rate == 431 ? 431 : 474) * 2 / 2 - 1;
	dsi_w(fbdiv & 0xff, DSI_PLL_CTRL(1));
	dsi_w((dsi_r(DSI_PLL_CTRL(2)) & ~7u) | ((fbdiv >> 8) & 7), DSI_PLL_CTRL(2));
	dsi_w((dsi_r(DSI_PLL_CTRL(3)) & ~0x3fu) | 26, DSI_PLL_CTRL(3));
	dsi_w((dsi_r(DSI_PLL_CTRL(8)) & ~0xfu) | 1, DSI_PLL_CTRL(8));
	dsi_w(15, DSI_PLL_CTRL(9));
	dsi_w(q20_fb_clkset ? 3 : 7, DSI_PLL_CTRL(10));
	dsi_w(pd->pll[0], DSI_PLL_CTRL(0));
	for (i = 0; i < 12; i++)
		dsi_w(pd->timing[i], DSI_PHY_TIMING(i));

	/* mipi_dsi_clk_enable() */
	dsi_w(dsi_r(DSI_PLL_CTRL(0)) | 1, DSI_PLL_CTRL(0));
	for (n = 0; n < 1000 && !(dsi_r(DSI_PLL_STATUS) & 1); n++)
		udelay(100);
	v = dsi_r(DSI_PLL_STATUS);
	pr_info("dsi: PLL %d MHz: CTRL_0..3 0x%02x 0x%02x 0x%02x 0x%02x CTRL_8..10 0x%02x 0x%02x 0x%02x, STATUS 0x%x after %u us: %s\n",
		q20_fb_rate == 431 ? 431 : 474, dsi_r(DSI_PLL_CTRL(0)),
		dsi_r(DSI_PLL_CTRL(1)), dsi_r(DSI_PLL_CTRL(2)), dsi_r(DSI_PLL_CTRL(3)),
		dsi_r(DSI_PLL_CTRL(8)), dsi_r(DSI_PLL_CTRL(9)), dsi_r(DSI_PLL_CTRL(10)),
		v, n * 100, (v & 1) ? "locked" : "NOT LOCKED");
	if (!(v & 1)) {
		pr_err("dsi: the DSI PLL does not lock: REG_0..4 0x%x 0x%x 0x%x 0x%x 0x%x CAL 0x%x. Stopping before the link clocks\n",
		       dsi_r(DSI_PHY_REG(0)), dsi_r(DSI_PHY_REG(1)),
		       dsi_r(DSI_PHY_REG(2)), dsi_r(DSI_PHY_REG(3)),
		       dsi_r(DSI_PHY_REG(4)), dsi_r(DSI_PHY_CAL_STATUS));
		return -EIO;
	}

	if (!q20_fb_clkset) {
		/*
		 * mipi_dsi_pclk_ctrl() and mipi_dsi_clk_ctrl() for two lanes,
		 * 24 bit: pixel = PLL output / 3, core = PLL output, both from
		 * source 3 (the DSI PHY PLL), no M/N.
		 */
		mm_w(0x2003, MM_DSI_PIXEL_NS);
		mm_w(0x05, MM_DSI_PIXEL_CC);
		mm_w(0x03, MM_DSI1_NS);
		mm_w(0x05, MM_DSI1_CC);
	} else {
		/* Keep BB10's MD and NS; enable what its mode bits ask for. */
		cc = mm_r(MM_DSI_PIXEL_CC);
		mm_w(cc | ((cc & 0xc0) ? BIT(5) : 0) | BIT(2) | BIT(0), MM_DSI_PIXEL_CC);
		cc = mm_r(MM_DSI1_CC);
		mm_w(cc | ((cc & 0xc0) ? BIT(5) : 0) | BIT(2) | BIT(0), MM_DSI1_CC);
	}
	/* dsi1_byte_clk at divider 1, dsi1_esc_clk as found or as asked */
	mm_w(mm_r(MM_DSI1_BYTE_NS) & ~(0xfu << 12), MM_DSI1_BYTE_NS);
	if (q20_fb_esc_div >= 1 && q20_fb_esc_div <= 16)
		mm_w((mm_r(MM_DSI1_ESC_NS) & ~(0xfu << 12)) |
		     ((q20_fb_esc_div - 1) << 12), MM_DSI1_ESC_NS);
	cc = mm_r(MM_DSI1_BYTE_CC);
	mm_w(cc | BIT(2), MM_DSI1_BYTE_CC);
	mm_w(cc | BIT(2) | BIT(0), MM_DSI1_BYTE_CC);
	cc = mm_r(MM_DSI1_ESC_CC);
	mm_w(cc | BIT(2), MM_DSI1_ESC_CC);
	mm_w(cc | BIT(2) | BIT(0), MM_DSI1_ESC_CC);
	rc = 0;
	if (!q20_fb_runs(MM_VEC_B, BIT(21), 10))
		rc = -EIO;
	if (!q20_fb_runs(MM_VEC_I, BIT(1), 10))
		rc = -EIO;
	pr_info("dsi: link clocks: DSI1_CC 0x%08x NS 0x%08x, PIXEL_CC 0x%08x MD 0x%x NS 0x%08x, BYTE_CC 0x%08x NS 0x%x (%s), ESC_CC 0x%08x NS 0x%x (%s)\n",
		mm_r(MM_DSI1_CC), mm_r(MM_DSI1_NS), mm_r(MM_DSI_PIXEL_CC),
		mm_r(MM_DSI_PIXEL_MD), mm_r(MM_DSI_PIXEL_NS),
		mm_r(MM_DSI1_BYTE_CC), mm_r(MM_DSI1_BYTE_NS),
		(mm_r(MM_VEC_B) & BIT(21)) ? "HALTED" : "runs",
		mm_r(MM_DSI1_ESC_CC), mm_r(MM_DSI1_ESC_NS),
		(mm_r(MM_VEC_I) & BIT(1)) ? "HALTED" : "runs");
	if (rc) {
		pr_err("dsi: the byte or escape clock does not start (VEC_B 0x%08x VEC_I 0x%08x)\n",
		       mm_r(MM_VEC_B), mm_r(MM_VEC_I));
		return rc;
	}

	/* All four link clocks run: let the core out of reset. */
	v = mm_r(MM_SW_RESET_CORE);
	mm_w(v & ~RST_CORE_DSI1, MM_SW_RESET_CORE);
	usleep_range(1000, 1200);
	pr_info("dsi: DSI1 core reset released: SW_RESET_CORE 0x%08x -> 0x%08x, STATUS 0x%08x FIFO 0x%08x\n",
		v, mm_r(MM_SW_RESET_CORE), dsi_r(DSI_STATUS), dsi_r(DSI_FIFO_STATUS));
	if (mm_r(MM_SW_RESET_CORE) & RST_CORE_DSI1) {
		pr_err("dsi: the DSI1 core reset does not release\n");
		return -EIO;
	}

	/* mipi_dsi_on(): software reset, stream geometry, host */
	dsi_w(1, DSI_SOFT_RESET);
	dsi_w(0, DSI_SOFT_RESET);
	v = ((Q20_XRES * 3 + 1) << 16) | 0x39;		/* DCS long write, vc 0 */
	dsi_w(v, DSI_STREAM1_CTRL);
	dsi_w(v, DSI_STREAM0_CTRL);
	v = (Q20_YRES << 16) | Q20_XRES;
	dsi_w(v, DSI_STREAM1_TOTAL);
	dsi_w(v, DSI_STREAM0_TOTAL);

	/* mipi_dsi_host_init(), command mode */
	dsi_w((1 << 20) | 8, DSI_CMD_MDP_CTRL);		/* interleave 1, RGB888 */
	dsi_w(BIT(16) | (0x3c << 8) | 0x2c, DSI_CMD_MDP_DCS);
	dsi_w(BIT(28) | (q20_fb_lp ? BIT(26) : 0), DSI_CMD_DMA_CTRL);
	dsi_w(((q20_fb_mdp_trig & 7) << 4) | 4, DSI_TRIG_CTRL);	/* DMA: software */
	dsi_w(0, DSI_LANE_SWAP);
	dsi_w((4 << 8) | pd->clk_pre, DSI_CLKOUT_TIMING);
	dsi_w(1, DSI_EOT_PACKET);			/* append EoT */
	dsi_w(0x13ff37e0, DSI_ERR_INT_MASK0);
	dsi_w(0, DSI_INT_CTRL);
	dsi_w(0x23f, DSI_CLK_CTRL);
	v = BIT(8) | BIT(5) | BIT(4) | BIT(2) | BIT(0);	/* clock lane, 2 lanes, command mode, enable */
	if (q20_fb_keep_ctrl_hi)
		v |= ctrl0 & 0xf0000000;
	dsi_w(v, DSI_CTRL);
	q20_fb_dsi_ack_errors(false);
	q->err_ack = q->err_timeout = q->err_fifo = q->err_status = q->err_dln0 = 0;
	dsi_w(dsi_r(DSI_INT_CTRL), DSI_INT_CTRL);	/* drop stale status */

	if (q20_fb_irq && !q->irq_storm) {
		static bool requested;

		if (!requested) {
			rc = (DSI1_IRQ > 0) ? request_irq(DSI1_IRQ, q20_fb_dsi_isr, 0, "q20-fb-dsi", q) : -ENOENT;
			if (rc)
				pr_err("dsi: request_irq(%d) = %d: polling\n", DSI1_IRQ, rc);
			else
				requested = true;
		}
		if (requested) {
			q->dsi_irq_on = true;
			/* "MDP done" is unmasked per frame */
			dsi_w(DSI_INT_DMA_MASK | DSI_INT_ERROR_MASK, DSI_INT_CTRL);
		}
	}
	q->dsi_ready = true;
	usleep_range(2000, 2500);
	v = dsi_r(DSI_STATUS);
	if (v & 0xf)
		pr_warn("dsi: the host is busy right after its reset: STATUS 0x%08x\n", v);
	pr_info("dsi: host up: CTRL 0x%08x STATUS 0x%08x FIFO 0x%08x INT 0x%08x CLK_CTRL 0x%x, commands in %s, interrupts %s\n",
		dsi_r(DSI_CTRL), dsi_r(DSI_STATUS), dsi_r(DSI_FIFO_STATUS),
		dsi_r(DSI_INT_CTRL), dsi_r(DSI_CLK_CTRL),
		q20_fb_lp ? "LP" : "HS", q->dsi_irq_on ? "on" : "off (polling)");
	return q20_fb_step_ulps_exit();
}

static int q20_fb_step_mdp(void);

/*
 * A read the panel does not answer leaves the host waiting for the bus
 * turn-around: busy for good, and every later frame fails (seen on the
 * device: the refresh stopped after two).  Reads are optional, frames
 * are not: set the host, and MDP if it was set up, up again.
 */
static void q20_fb_dsi_rehost(const char *what)
{
	struct q20_fb_dev *q = &q20fb;
	bool mdp = q->mdp_ready;
	u32 st = 0;
	int n, rc;

	if (!q->dsi_ready)
		return;
	for (n = 0; n < 100; n++) {
		st = dsi_r(DSI_STATUS);
		if (!(st & 0xf))
			return;
		usleep_range(500, 700);
	}
	q->rehost++;
	pr_warn("%s: the failed read left the DSI host busy (STATUS 0x%08x): running dsi%s again so that frames go on\n",
		what, st, mdp ? " and mdp" : "");
	rc = q20_fb_step_dsi();
	if (!rc && mdp)
		rc = q20_fb_step_mdp();
	if (rc)
		pr_err("%s: the host did not come up again (%d)\n", what, rc);
	else
		pr_info("%s: host%s up again\n", what, mdp ? " and MDP" : "");
}

static int q20_fb_read_and_log(u8 reg, const char *what, int *store)
{
	u32 raw = 0;
	int v = q20_fb_dsi_read1(reg, &raw);

	*store = v < 0 ? -2 : v;
	if (v < 0) {
		pr_err("%s: read of %02Xh failed (%d), RDBK_DATA0 0x%08x\n", what, reg, v, raw);
		q20_fb_dsi_ack_errors(true);
		q20_fb_dsi_rehost(what);
		return v;
	}
	pr_info("%s: %02Xh = 0x%02x (RDBK_DATA0 0x%08x)\n", what, reg, v, raw);
	return v;
}

/* Soft: a panel that does not answer must not stop the chain. */
static int q20_fb_step_rddpm(void)
{
	int v = q20_fb_read_and_log(0x0a, "rddpm", &q20fb.rddpm);

	if (v >= 0)
		pr_info("rddpm: 0x%02x: booster %s, sleep %s, display %s -> %s\n", v,
			(v & 0x80) ? "on" : "off", (v & 0x10) ? "out" : "IN",
			(v & 0x04) ? "on" : "OFF",
			((v & 0x14) == 0x14) ? "panel is ON (the stock test)" : "panel is NOT on");
	return v < 0 ? v : 0;
}

static int q20_fb_step_id(void)
{
	int a = q20_fb_read_and_log(0xda, "id", &q20fb.id1);
	int b = q20_fb_read_and_log(0xdb, "id", &q20fb.id2);

	return (a < 0) ? a : (b < 0 ? b : 0);
}

static int q20_fb_step_window(void)
{
	static const u8 caset[5] = { 0x2a, 0x00, 0x00, (Q20_XRES - 1) >> 8, (Q20_XRES - 1) & 0xff };
	static const u8 paset[5] = { 0x2b, 0x00, 0x00, (Q20_YRES - 1) >> 8, (Q20_YRES - 1) & 0xff };
	int rc = q20_fb_dsi_pkt(DT_DCS_LWRITE, caset, 5);

	if (!rc)
		rc = q20_fb_dsi_pkt(DT_DCS_LWRITE, paset, 5);
	pr_info("window: 2Ah/2Bh 0..%d: %d\n", Q20_XRES - 1, rc);
	return rc;
}

/*
 * The stock reset pulse: low 1 ms, high 1 ms, low 1 ms,
 * high, 10 ms.  Only the output latch is written; the pin has to be the
 * GPIO output BB10 left (GPIO_CFG97 0x2c0 on the device).
 */
static int q20_fb_step_reset(void)
{
	struct q20_fb_dev *q = &q20fb;
	void __iomem *io = q->tlmm + TLMM_IN_OUT(Q20_GPIO_LCD_RESET);
	u32 cfg = readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_LCD_RESET));

	if (TLMM_CFG_FUNC(cfg) != 0 || !(cfg & TLMM_CFG_OE)) {
		pr_err("reset: GPIO_CFG97 0x%x is not a GPIO output; pin configuration is not changed here\n", cfg);
		return -EIO;
	}
	if (!q20_fb_reset_line("reset") && !q20_fb_force_reset) {
		pr_err("reset: not pulsed: the line was found low, so the pulse would end with the panel out of reset while BB10 has its bias off. board_q20_display.force_reset=1 overrides\n");
		return -EPERM;
	}
	pr_info("reset: GPIO_CFG97 0x%x IN_OUT 0x%x: pulsing the panel reset\n",
		cfg, readl_relaxed(io));
	writel_relaxed(0, io);
	mb();
	usleep_range(1000, 1100);
	writel_relaxed(BIT(1), io);
	mb();
	usleep_range(1000, 1100);
	writel_relaxed(0, io);
	mb();
	usleep_range(1000, 1100);
	writel_relaxed(BIT(1), io);
	mb();
	msleep(10);
	pr_info("reset: done, IN_OUT 0x%x\n", readl_relaxed(io));
	return 0;
}

static int q20_fb_step_panel_init(void)
{
	int i, rc;

	for (i = 0; i < ARRAY_SIZE(q20_panel_init_pkts); i++) {
		const struct q20_dsi_pkt *p = &q20_panel_init_pkts[i];

		rc = q20_fb_dsi_pkt(p->dtype, p->data, p->len);
		if (rc) {
			pr_err("panel-init: packet %d (type 0x%02x, %02Xh) failed: %d\n",
			       i, p->dtype, p->data[0], rc);
			return rc;
		}
		if (p->wait_ms)
			msleep(p->wait_ms);
	}
	pr_info("panel-init: %d packets sent\n", i);
	return 0;
}

static int q20_fb_step_sleepout(void)
{
	static const u8 c[2] = { 0x11, 0x00 };
	int rc = q20_fb_dsi_pkt(DT_DCS_WRITE, c, 2);

	msleep(125);
	pr_info("sleepout: 11h: %d\n", rc);
	return rc;
}

static int q20_fb_step_dispon(void)
{
	static const u8 c[2] = { 0x29, 0x00 };
	int rc = q20_fb_dsi_pkt(DT_DCS_WRITE, c, 2);

	msleep(50);
	pr_info("dispon: 29h: %d\n", rc);
	return rc;
}

/* ---- MDP ------------------------------------------------------------------------ */

static irqreturn_t q20_fb_mdp_isr(int irq, void *data)
{
	struct q20_fb_dev *q = &q20fb;
	u32 st = mdp_r(MDP_INTR_STATUS);

	mdp_w(st, MDP_INTR_CLEAR);
	q->n_mdp_irq++;
	q->last_mdp_st = st;
	if (st & MDP_INT_OVERLAY0_DONE)
		q->n_ov_done++;
	if (st & MDP_INT_DMA_P_DONE)
		q->n_dmap_done++;
	if (st & MDP_INT_PRIM_UNDERRUN)
		q->n_underrun++;
	if (q20_fb_storm(irq, "MDP")) {
		mdp_w(0, MDP_INTR_ENABLE);
		q->mdp_irq_on = false;
	}
	wake_up(&q->wq);
	return IRQ_HANDLED;
}

static int q20_fb_step_mdp_reset(void)
{
	int n;

	if (!q20_fb_mdp_bus_on())
		return -EIO;
	mdp_w(BIT(0) | BIT(2), MDP_SW_RESET);	/* overlay 0, DMA_P */
	for (n = 0; n < 1000 && (mdp_r(MDP_SW_RESET) & (BIT(0) | BIT(2))); n++)
		udelay(100);
	pr_info("mdp-reset: SW_RESET 0x%x after %d us\n", mdp_r(MDP_SW_RESET), n * 100);
	return (mdp_r(MDP_SW_RESET) & (BIT(0) | BIT(2))) ? -EIO : 0;
}

static int q20_fb_step_mdp(void)
{
	struct q20_fb_dev *q = &q20fb;
	u32 size = (Q20_YRES << 16) | Q20_XRES;
	u32 intf, v, rgb = MDP_PIPE(MDP_PIPE_RGB1);
	int i, rc;

	if (!q->clk_ready || !q20_fb_mdp_bus_on()) {
		pr_err("mdp: the MDP clocks are off (step clk first)\n");
		return -EIO;
	}
	q->mdp_ready = false;
	q->mdp_irq_on = false;
	if (q->dsi_ready && q20_fb_dsi_wait_idle("mdp", 60))
		return -EBUSY;
	if (q20_fb_hard_reset) {
		/*
		 * A frame the DSI host did not take leaves MDP busy for good
		 * (device: no kick finished after the first).  The core reset
		 * puts every MDP register back to its default.
		 */
		v = mm_r(MM_SW_RESET_CORE);
		mdp_w(0, MDP_INTR_ENABLE);
		mm_w(v | RST_CORE_MDP, MM_SW_RESET_CORE);
		udelay(50);
		mm_w(v & ~RST_CORE_MDP, MM_SW_RESET_CORE);
		usleep_range(1000, 1200);
		pr_info("mdp: core reset pulsed: SW_RESET_CORE 0x%08x, version 0x%08x\n",
			mm_r(MM_SW_RESET_CORE), mdp_r(MDP_VERSION));
		if (!mdp_r(MDP_VERSION))
			return -EIO;
	}
	intf = mdp_r(MDP_DISP_INTF_SEL);
	pr_info("mdp: as found: version 0x%08x INTF_SEL 0x%x INTR_ENABLE 0x%x STATUS 0x%x LM_IN_CFG 0x%x OVP0_CFG 0x%x OPMODE 0x%x DMA_P_CFG 0x%08x TEAR_EN 0x%x\n",
		mdp_r(MDP_VERSION), intf, mdp_r(MDP_INTR_ENABLE),
		mdp_r(MDP_INTR_STATUS), mdp_r(MDP_LM_IN_CFG), mdp_r(MDP_OVP0_CFG),
		mdp_r(MDP_OVP0_OPMODE), mdp_r(MDP_DMA_P_CFG), mdp_r(MDP_TEAR_CHECK_EN));

	/* the part of mdp4_hw_init() a single RGB layer needs */
	mdp_w(0, MDP_INTR_ENABLE);
	mdp_w(0xffffffff, MDP_INTR_CLEAR);
	mdp_w(0x0707ffff, MDP_CS_CONTROLLER0);
	mdp_w(0x03073f3f, MDP_CS_CONTROLLER1);
	mdp_w(0x02222, MDP_MAX_RD_PENDING);
	mdp_w(0x47, MDP_DMA_P_FETCH_CFG);
	for (i = 0; i < 4; i++)
		mdp_w(0x47, MDP_PIPE(i) + MDP_PIPE_FETCH_CFG);
	mdp_w(1, MDP_LM_IN_CFG_UPDATE);
	mdp_w(1, MDP_RESET_STATUS);
	for (i = 0; i < 3; i++) {
		mdp_w(0x10, MDP_OVP0_BLEND(i));
		mdp_w(0xff, MDP_OVP0_BLEND(i) + 4);
		mdp_w(0x00, MDP_OVP0_BLEND(i) + 8);
	}

	/* mdp4_display_intf_sel(PRIMARY_INTF_SEL, DSI_CMD_INTF) */
	mdp_w((intf & ~0x83u) | 0x82, MDP_DISP_INTF_SEL);
	/* mdp4_overlay_update_dsi_cmd(): stream id of DMA_P, no MDP trigger */
	mdp_w(0x10, MDP_DSI_CMD_MODE_ID);
	mdp_w(0x00, MDP_DSI_CMD_MODE_TRIG);
	/* tear check off: a frame starts when it is kicked */
	v = mdp_r(MDP_TEAR_CHECK_EN);
	mdp_w(v & ~1u, MDP_TEAR_CHECK_EN);

	/* DMA_P: 720x720, RGB888 to the panel */
	v = mdp_r(MDP_DMA_P_CFG) & 0xf0000000;
	mdp_w(v | (q20_fb_swap && q20_fb_path ? MDP_DMA_P_CFG_BGR888 : MDP_DMA_P_CFG_RGB888),
	      MDP_DMA_P_CFG);
	mdp_w(size, MDP_DMA_P_SIZE);
	mdp_w(0, MDP_DMA_P_XY);

	if (q20_fb_path) {
		/* DMA_P reads the RGB888 copy; overlay 0 is not kicked */
		mdp_w(size, MDP_OVP0_SIZE);
		mdp_w(0x08, MDP_OVP0_CFG);
		mdp_w(q->shadow.phys, MDP_DMA_P_ADDR);
		mdp_w(Q20_SH_STRIDE, MDP_DMA_P_STRIDE);
	} else {
		/* RGB1 at the base stage of mixer 0, nothing else staged */
		mdp_w(size, rgb + MDP_PIPE_SRC_SIZE);
		mdp_w(0, rgb + MDP_PIPE_SRC_XY);
		mdp_w(size, rgb + MDP_PIPE_DST_SIZE);
		mdp_w(0, rgb + MDP_PIPE_DST_XY);
		mdp_w(q->fb.phys, rgb + MDP_PIPE_SRCP0_ADDR);
		mdp_w(Q20_FB_STRIDE, rgb + MDP_PIPE_SRC_YSTRIDE);
		mdp_w(MDP_FMT_BGRX8888, rgb + MDP_PIPE_SRC_FORMAT);
		mdp_w(q20_fb_swap ? MDP_UNPACK_RGBX : MDP_UNPACK_BGRX,
		      rgb + MDP_PIPE_SRC_UNPACK);
		mdp_w(0, rgb + MDP_PIPE_OP_MODE);
		mdp_w(MDP_PHASE_STEP_1X, rgb + MDP_PIPE_PHASEX_STEP);
		mdp_w(MDP_PHASE_STEP_1X, rgb + MDP_PIPE_PHASEY_STEP);
		mdp_w(1 << (4 * MDP_PIPE_RGB1), MDP_LM_IN_CFG);
		/* mdp4_overlayproc_cfg(), direct out */
		mdp_w(size, MDP_OVP0_SIZE);
		mdp_w(q->fb.phys, MDP_OVP0_ADDR);
		mdp_w(Q20_FB_STRIDE, MDP_OVP0_STRIDE);
		mdp_w(0x01, MDP_OVP0_CFG);
		mdp_w(0, MDP_OVP0_OPMODE);
		mdp_w(q->fb.phys, MDP_DMA_P_ADDR);
		mdp_w(Q20_FB_STRIDE, MDP_DMA_P_STRIDE);
		mdp_w(BIT(2 + MDP_PIPE_RGB1) | BIT(0), MDP_REG_FLUSH);
	}
	q->mdp_path = q20_fb_path;
	q->mdp_swap = !!q20_fb_swap;

	if (q20_fb_irq && !q->irq_storm) {
		static bool requested;

		if (!requested) {
			rc = (MDP_IRQ > 0) ? request_irq(MDP_IRQ, q20_fb_mdp_isr, 0, "q20-fb-mdp", q) : -ENOENT;
			if (rc)
				pr_err("mdp: request_irq(%d) = %d: polling\n", MDP_IRQ, rc);
			else
				requested = true;
		}
		if (requested) {
			q->mdp_irq_on = true;
			mdp_w(MDP_INT_OVERLAY0_DONE | MDP_INT_DMA_P_DONE |
			      MDP_INT_PRIM_UNDERRUN, MDP_INTR_ENABLE);
		}
	}
	q->mdp_ready = true;
	pr_info("mdp: path %s: INTF_SEL 0x%x LM_IN_CFG 0x%x OVP0_CFG 0x%x DMA_P_CFG 0x%08x ADDR 0x%08x STRIDE %u, RGB1 FORMAT 0x%x UNPACK 0x%08x ADDR 0x%08x, interrupts %s\n",
		q20_fb_path ? "dma" : "ov", mdp_r(MDP_DISP_INTF_SEL),
		mdp_r(MDP_LM_IN_CFG), mdp_r(MDP_OVP0_CFG), mdp_r(MDP_DMA_P_CFG),
		mdp_r(MDP_DMA_P_ADDR), mdp_r(MDP_DMA_P_STRIDE),
		mdp_r(rgb + MDP_PIPE_SRC_FORMAT), mdp_r(rgb + MDP_PIPE_SRC_UNPACK),
		mdp_r(rgb + MDP_PIPE_SRCP0_ADDR), q->mdp_irq_on ? "on" : "off (polling)");
	return 0;
}

/* B, G, R, x -> B, G, R (or R, G, B with swap): the copy DMA_P reads. */
static void q20_fb_fill_shadow(void)
{
	const u32 *s = q20fb.fb.virt;
	u8 *d = q20fb.shadow.virt;
	int n;

	for (n = Q20_XRES * Q20_YRES; n; n--, s++, d += 3) {
		u32 p = *s;

		d[0] = p;
		d[1] = p >> 8;
		d[2] = p >> 16;
	}
}

/*
 * One frame.  With the "ov" path overlay 0 is kicked and feeds DMA_P, which
 * hands the pixels to the DSI host; mdp4_overlay_dsi_cmd.c waits for "DMA_P
 * done" in that case, not for "overlay 0 done".  On the device the first
 * frame gave "overlay 0 done" alone while the DSI1 core was still in reset,
 * and no later kick finished.  So a frame counts as sent when DMA_P or the
 * DSI host ("MDP done") says so; "overlay 0 done" alone is a failure.
 */
static int q20_fb_frame(bool verbose)
{
	struct q20_fb_dev *q = &q20fb;
	unsigned int ov = q->n_ov_done, dm = q->n_dmap_done, dmdp = q->n_dsi_mdp;
	unsigned long t0, end;
	bool got_ov = false, got_dm = false, got_dsi = false;
	u32 st;

	if (!q->mdp_ready || !q->dsi_ready)
		return -ENODEV;
	q->frames++;
	if (q20_fb_dsi_wait_idle("frame", 60)) {
		q->frame_fail++;
		q->fail_run++;
		return -EBUSY;
	}
	q20_fb_dsi_ulps_guard("frame");
	if (!q->mdp_irq_on)
		mdp_w(MDP_INT_OVERLAY0_DONE | MDP_INT_DMA_P_DONE, MDP_INTR_CLEAR);
	if (q->mdp_path)
		q20_fb_fill_shadow();
	q20_fb_dsi_mdp_mask(true);
	t0 = jiffies;
	end = t0 + msecs_to_jiffies(200);
	if (q->mdp_path)
		mdp_w(0, MDP_DMA_P_START);
	else
		mdp_w(0, MDP_OVERLAY0_START);
	if (q20_fb_mdp_trig == 4)
		dsi_w(1, DSI_CMD_MDP_TRIGGER);

	for (;;) {
		if (!q->mdp_irq_on) {
			st = mdp_r(MDP_INTR_STATUS) &
				(MDP_INT_OVERLAY0_DONE | MDP_INT_DMA_P_DONE);
			if (st) {
				mdp_w(st, MDP_INTR_CLEAR);
				q->last_mdp_st = st;
				if (st & MDP_INT_OVERLAY0_DONE)
					q->n_ov_done++;
				if (st & MDP_INT_DMA_P_DONE)
					q->n_dmap_done++;
			}
		}
		if (!q->dsi_irq_on) {
			st = dsi_r(DSI_INT_CTRL);
			if (st & DSI_INT_MDP_DONE) {
				dsi_w((st & DSI_INT_MASKS) | DSI_INT_MDP_DONE, DSI_INT_CTRL);
				q->last_dsi_st = st;
				q->n_dsi_mdp++;
			}
		}
		got_ov = q->n_ov_done != ov;
		got_dm = q->n_dmap_done != dm;
		got_dsi = q->n_dsi_mdp != dmdp;
		/* the pixels have left when both ends say so */
		if (got_dsi && got_dm)
			break;
		if (!time_before(jiffies, end))
			break;
		/* once one end is done the other follows within a frame time */
		if ((got_dm || got_dsi) && time_before(jiffies + msecs_to_jiffies(30), end))
			end = jiffies + msecs_to_jiffies(30);
		if (q->mdp_irq_on && q->dsi_irq_on)
			wait_event_timeout(q->wq, q->n_ov_done != ov + got_ov ||
					   q->n_dmap_done != dm + got_dm ||
					   q->n_dsi_mdp != dmdp + got_dsi,
					   msecs_to_jiffies(10));
		else
			usleep_range(500, 700);
	}
	q20_fb_dsi_mdp_mask(false);

	if (got_dm || got_dsi) {
		q->frame_ok++;
		q->fail_run = 0;
		if (verbose)
			pr_info("frame %u: sent in %u ms: overlay0 done %d, DMA_P done %d, DSI 'MDP done' %d; MDP status 0x%x (underrun %u), DSI INT 0x%08x STATUS 0x%08x FIFO 0x%08x\n",
				q->frames, jiffies_to_msecs(jiffies - t0),
				got_ov, got_dm, got_dsi, mdp_r(MDP_INTR_STATUS),
				q->n_underrun, dsi_r(DSI_INT_CTRL), dsi_r(DSI_STATUS),
				dsi_r(DSI_FIFO_STATUS));
		return 0;
	}
	q->frame_fail++;
	q->fail_run++;
	if (verbose || q->fail_run == 1) {
		pr_err("frame %u: NOT sent in 200 ms: %s. MDP status 0x%x enable 0x%x +0x10 0x%x +0x14 0x%x +0x18 0x%x, DSI INT 0x%08x STATUS 0x%08x FIFO 0x%08x, SW_RESET_CORE 0x%08x VEC_B 0x%08x VEC_C 0x%08x VEC_E 0x%08x\n",
		       q->frames,
		       got_ov ? "overlay 0 finished but neither DMA_P nor the DSI host passed the pixels on"
			      : "nothing finished, not even overlay 0",
		       mdp_r(MDP_INTR_STATUS), mdp_r(MDP_INTR_ENABLE),
		       mdp_r(0x10), mdp_r(0x14), mdp_r(0x18),
		       dsi_r(DSI_INT_CTRL), dsi_r(DSI_STATUS), dsi_r(DSI_FIFO_STATUS),
		       mm_r(MM_SW_RESET_CORE), mm_r(MM_VEC_B), mm_r(MM_VEC_C),
		       mm_r(MM_VEC_E));
		q20_fb_dsi_ack_errors(true);
		pr_err("frame: MDP is left busy by this; run dsi+mdp before the next frame\n");
	}
	return -ETIMEDOUT;
}

static int q20_fb_step_frame(void) { return q20_fb_frame(true); }

/* ---- the picture ------------------------------------------------------------------ */

static void q20_fb_rect(int x, int y, int w, int h, u32 rgb)
{
	u32 *fb = q20fb.fb.virt;
	int i, j;

	if (x < 0 || y < 0 || x + w > Q20_XRES || y + h > Q20_YRES)
		return;
	/* @rgb is 0xRRGGBB; with swap the buffer has red in byte 0 */
	if (q20_fb_swap)
		rgb = (rgb & 0xff00ff00) | ((rgb >> 16) & 0xff) | ((rgb & 0xff) << 16);
	for (j = y; j < y + h; j++)
		for (i = x; i < x + w; i++)
			fb[j * Q20_XRES + i] = rgb;
}

static void q20_fb_text(int x, int y, int scale, u32 rgb, const char *s)
{
#ifdef CONFIG_FONT_8x16
	const u8 *font = font_vga_8x16.data;
	int r, c;

	for (; *s; s++, x += 8 * scale) {
		const u8 *g = font + (unsigned char)*s * 16;

		for (r = 0; r < 16; r++)
			for (c = 0; c < 8; c++)
				if (g[r] & (0x80 >> c))
					q20_fb_rect(x + c * scale, y + r * scale,
						    scale, scale, rgb);
	}
#endif
}

/*
 * Nothing BB10 draws looks like this: eight colour bars (white, yellow,
 * cyan, green, magenta, red, blue, black from the left), a grey ramp, a
 * white frame one pixel inside the edge and the words Q20 LINUX.
 */
static int q20_fb_step_bars(void)
{
	static const u32 bar[8] = {
		0xffffff, 0xffff00, 0x00ffff, 0x00ff00,
		0xff00ff, 0xff0000, 0x0000ff, 0x000000,
	};
	int i;

	q20_fb_rect(0, 0, Q20_XRES, Q20_YRES, 0x000000);
	for (i = 0; i < 8; i++)
		q20_fb_rect(i * 90, 0, 90, 400, bar[i]);
	for (i = 0; i < 240; i++)
		q20_fb_rect(i * 3, 400, 3, 48, (i * 255 / 239) * 0x010101);
	q20_fb_text(72, 462, 8, 0xffffff, "Q20 LINUX");
	q20_fb_text(120, 612, 4, 0x00ff00, "3.4.113 FB TEST");
	q20_fb_rect(1, 1, Q20_XRES - 2, 1, 0xffffff);
	q20_fb_rect(1, Q20_YRES - 2, Q20_XRES - 2, 1, 0xffffff);
	q20_fb_rect(1, 1, 1, Q20_YRES - 2, 0xffffff);
	q20_fb_rect(Q20_XRES - 2, 1, 1, Q20_YRES - 2, 0xffffff);
	pr_info("bars: drawn (8 bars W Y C G M R B K, grey ramp, 'Q20 LINUX' in white, '3.4.113 FB TEST' in green)\n");
	return 0;
}

/* ---- frame buffer ------------------------------------------------------------------- */

static int q20_fb_setcolreg(unsigned regno, unsigned red, unsigned green,
			    unsigned blue, unsigned transp, struct fb_info *info)
{
	if (regno >= 16)
		return 1;
	((u32 *)info->pseudo_palette)[regno] =
		((red >> 8) << info->var.red.offset) | ((green >> 8) << 8) |
		((blue >> 8) << info->var.blue.offset);
	return 0;
}

/* ---- frames on request ------------------------------------------------------------- */

/*
 * One pushed frame, timed.  Called with the lock held.  A frame that is
 * not taken leaves MDP busy and every later one fails; after two in a row
 * the host and MDP are set up again, as after a failed read, at most five
 * times.
 */
static int q20_fb_push_locked(void)
{
	struct q20_fb_dev *q = &q20fb;
	ktime_t t0 = ktime_get();
	unsigned int us;
	int rc;

	rc = q20_fb_frame(false);
	us = (unsigned int)ktime_us_delta(ktime_get(), t0);
	q->n_push++;
	q->last_push = jiffies;
	if (rc) {
		q->n_push_fail++;
		if (q->fail_run >= 2 && q->n_push_recover < 5) {
			int rc2;

			q->n_push_recover++;
			pr_warn("push: %u frames in a row failed (%d): running dsi and mdp again (%u of 5)\n",
				q->fail_run, rc, q->n_push_recover);
			rc2 = q20_fb_step_dsi();
			if (!rc2)
				rc2 = q20_fb_step_mdp();
			if (rc2)
				pr_err("push: the host did not come up again (%d)\n", rc2);
			else
				q->fail_run = 0;
		}
	} else {
		q->push_us_last = us;
		q->push_us_sum += us;
		if (us > q->push_us_max)
			q->push_us_max = us;
	}
	return rc;
}

static void q20_fb_push_fn(struct work_struct *work)
{
	struct q20_fb_dev *q = &q20fb;

	mutex_lock(&q->lock);
	q->push_rc = q20_fb_push_locked();
	mutex_unlock(&q->lock);
}

/*
 * Called with the frame buffer's own lock held (do_fb_ioctl()), which the
 * steps never take after the buffer is registered.
 */
static int q20_fb_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg)
{
	struct q20_fb_dev *q = &q20fb;
	int rc;

	if (cmd != Q20FB_IOC_PUSH && cmd != Q20FB_IOC_WAIT)
		return -ENOTTY;
	if (!q20_fb_push || !q->push_wq)
		return -ENOTTY;
	if (cmd == Q20FB_IOC_WAIT) {
		flush_work(&q->push_work);
		/* a frame of the refresh work or of a step */
		mutex_lock(&q->lock);
		rc = q->push_rc;
		mutex_unlock(&q->lock);
		return rc;
	}
	if (arg & ~(unsigned long)Q20FB_PUSH_ASYNC)
		return -EINVAL;
	if (!q->mdp_ready || !q->dsi_ready)
		return -ENODEV;
	if (!q->push_mode) {
		q->push_mode = true;
		pr_info("push: frames on request from now on (pid %d); the timer only after %d ms without one\n",
			task_tgid_nr(current), q20_fb_idle_ms);
	}
	q->last_push = jiffies;
	if (arg & Q20FB_PUSH_ASYNC) {
		q->n_push_async++;
		queue_work(q->push_wq, &q->push_work);
		return 0;
	}
	flush_work(&q->push_work);
	mutex_lock(&q->lock);
	rc = q->push_rc = q20_fb_push_locked();
	mutex_unlock(&q->lock);
	return rc;
}

static int q20_fb_blank(int blank, struct fb_info *info);

static const struct fb_ops q20_fb_ops = {
	.owner		= THIS_MODULE,
	FB_DEFAULT_IOMEM_OPS,
	.fb_setcolreg	= q20_fb_setcolreg,
	.fb_ioctl	= q20_fb_ioctl,
	.fb_blank	= q20_fb_blank,
};

static void q20_fb_refresh_fn(struct work_struct *work)
{
	struct q20_fb_dev *q = &q20fb;
	int ms = q20_fb_refresh_ms;
	bool idle = true;

	mutex_lock(&q->lock);
	if (q->push_mode && q20_fb_push) {
		/* frames come by ioctl: only fill a gap of idle_ms */
		int gap = q20_fb_idle_ms;

		idle = gap > 0 &&
		       time_after_eq(jiffies, q->last_push + msecs_to_jiffies(gap));
		ms = gap < 100 ? 1000 : gap;
		if (!idle)
			q->n_auto_skip++;
	}
	if (q->auto_refresh && idle) {
		q20_fb_frame(false);
		if (q->fail_run >= 2) {
			q->auto_refresh = false;
			pr_err("auto: two frames in a row failed, refresh stopped (dsi+mdp+auto starts it again)\n");
		}
	}
	if (q->auto_refresh)
		schedule_delayed_work(&q->refresh_work,
				      msecs_to_jiffies(ms < 20 ? 20 : ms));
	mutex_unlock(&q->lock);
}

static int q20_fb_step_auto(void)
{
	struct q20_fb_dev *q = &q20fb;

	if (!q->mdp_ready || !q->dsi_ready)
		return -ENODEV;
	q->fail_run = 0;
	if (!q->auto_refresh) {
		q->auto_refresh = true;
		schedule_delayed_work(&q->refresh_work, msecs_to_jiffies(50));
	}
	pr_info("auto: a frame every %d ms\n", q20_fb_refresh_ms);
	return 0;
}

static int q20_fb_step_noauto(void)
{
	q20fb.auto_refresh = false;
	pr_info("noauto: refresh stopped\n");
	return 0;
}

static int q20_fb_step_fb(void)
{
	struct q20_fb_dev *q = &q20fb;
	struct fb_info *info;
	int rc;

	if (q->fb_registered)
		return q20_fb_step_auto();
	info = framebuffer_alloc(0, &q->pdev->dev);
	if (!info)
		return -ENOMEM;
	info->fbops = &q20_fb_ops;
	info->flags = 0;
	/* no VT switch around suspend: it unblanks a dark panel */
	info->skip_vt_switch = true;
	info->pseudo_palette = q->palette;
	info->screen_base = q->fb.virt;
	info->screen_size = Q20_FB_BYTES;
	strscpy(info->fix.id, "q20fb", sizeof(info->fix.id));
	info->fix.smem_start = q->fb.phys;
	info->fix.smem_len = PAGE_ALIGN(Q20_FB_BYTES);
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.line_length = Q20_FB_STRIDE;
	info->var.xres = info->var.xres_virtual = Q20_XRES;
	info->var.yres = info->var.yres_virtual = Q20_YRES;
	info->var.bits_per_pixel = 32;
	/* the order the mdp step programmed; fixed once registered */
	info->var.red.offset = q->mdp_swap ? 0 : 16;
	info->var.red.length = 8;
	info->var.green.offset = 8;
	info->var.green.length = 8;
	info->var.blue.offset = q->mdp_swap ? 16 : 0;
	info->var.blue.length = 8;
	info->var.width = 62;		/* mm, from the stock mode table */
	info->var.height = 62;
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.vmode = FB_VMODE_NONINTERLACED;
	rc = fb_alloc_cmap(&info->cmap, 256, 0);
	if (rc) {
		framebuffer_release(info);
		return rc;
	}
	/*
	 * fbcon may bind and print from inside register_framebuffer(); it
	 * draws into memory only, and the refresh work carries it to the panel.
	 */
	rc = register_framebuffer(info);
	if (rc) {
		pr_err("fb: register_framebuffer = %d\n", rc);
		fb_dealloc_cmap(&info->cmap);
		framebuffer_release(info);
		return rc;
	}
	q->info = info;
	q->fb_registered = true;
	pr_info("fb: fb%d registered: %dx%d, 32 bpp (%s), %u bytes at 0x%08lx, push ioctls %s\n",
		info->node, Q20_XRES, Q20_YRES, q->mdp_swap ? "R G B x" : "B G R x",
		info->fix.smem_len, q->fb.phys, q20_fb_push ? "on" : "off");
	return q20_fb_step_auto();
}

/*
 * Does the panel's tearing-effect pulse reach TLMM 0?  Reads the pin as
 * fast as the bus allows for 300 ms and counts the rising edges.  A panel
 * that scans 60 times a second with TE on gives about 18 edges 16.7 ms
 * apart.  Read only: the pin configuration is logged, not changed.
 */
static int q20_fb_step_te(void)
{
	struct q20_fb_dev *q = &q20fb;
	void __iomem *in = q->tlmm + TLMM_IN_OUT(Q20_GPIO_TE);
	u32 cfg = readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_TE));
	ktime_t t0 = ktime_get(), now, first = t0, last = t0, rise = t0;
	unsigned int edges = 0, samples = 0, high = 0;
	s64 high_us = 0;
	int prev, cur;

	prev = readl_relaxed(in) & 1;
	for (;;) {
		now = ktime_get();
		if (ktime_us_delta(now, t0) >= 300000)
			break;
		cur = readl_relaxed(in) & 1;
		samples++;
		high += cur;
		if (cur && !prev) {
			if (!edges++)
				first = now;
			last = rise = now;
		} else if (!cur && prev && edges) {
			high_us += ktime_us_delta(now, rise);
		}
		prev = cur;
		if (!(samples & 0x3ff))
			cond_resched();
	}
	pr_info("te: TLMM %d GPIO_CFG 0x%x (function %u, output %s): %u samples in 300 ms, %u high, %u rising edges",
		Q20_GPIO_TE, cfg, TLMM_CFG_FUNC(cfg), (cfg & TLMM_CFG_OE) ? "on" : "off",
		samples, high, edges);
	if (edges > 1)
		pr_cont(", period %lld us, high %lld us: TE arrives\n",
			(long long)div_s64(ktime_us_delta(last, first), edges - 1),
			(long long)div_s64(high_us, edges));
	else
		pr_cont(": no TE pulse train on this pin (level %d)\n", prev);
	return 0;
}

/* ---- chains --------------------------------------------------------------------------- */

static int q20_fb_step_video(void)
{
	struct q20_fb_dev *q = &q20fb;
	struct fb_info *info;
	int rc;

	/* Repoint live BB10 DSI1 Video Mode MDP4 RGB1 pipe to our physical FB */
	mdp_w(q->fb.phys, MDP_PIPE(MDP_PIPE_RGB1) + MDP_PIPE_SRCP0_ADDR);
	mdp_w(Q20_FB_STRIDE, MDP_PIPE(MDP_PIPE_RGB1) + MDP_PIPE_SRC_YSTRIDE);
	mdp_w(BIT(2 + MDP_PIPE_RGB1) | BIT(0), MDP_REG_FLUSH);
	pr_info("video: MDP4 RGB1 -> 0x%08lx stride %u flushed (60 Hz DSI video mode)\n",
		q->fb.phys, Q20_FB_STRIDE);
	q->video_on = true;

	if (q->fb_registered)
		return 0;
	info = framebuffer_alloc(0, &q->pdev->dev);
	if (!info)
		return -ENOMEM;
	info->fbops = &q20_fb_ops;
	info->flags = 0;
	/* no VT switch around suspend: it unblanks a dark panel */
	info->skip_vt_switch = true;
	info->pseudo_palette = q->palette;
	info->screen_base = q->fb.virt;
	info->screen_size = Q20_FB_BYTES;
	strscpy(info->fix.id, "rainierfb", sizeof(info->fix.id));
	info->fix.smem_start = q->fb.phys;
	info->fix.smem_len = PAGE_ALIGN(Q20_FB_BYTES);
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.line_length = Q20_FB_STRIDE;
	info->var.xres = info->var.xres_virtual = Q20_XRES;
	info->var.yres = info->var.yres_virtual = Q20_YRES;
	info->var.bits_per_pixel = 32;
	info->var.red.offset = 16;
	info->var.red.length = 8;
	info->var.green.offset = 8;
	info->var.green.length = 8;
	info->var.blue.offset = 0;
	info->var.blue.length = 8;
	info->var.width = 56;
	info->var.height = 56;
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.vmode = FB_VMODE_NONINTERLACED;
	rc = fb_alloc_cmap(&info->cmap, 256, 0);
	if (rc) {
		framebuffer_release(info);
		return rc;
	}
	rc = register_framebuffer(info);
	if (rc) {
		pr_err("video: register_framebuffer = %d\n", rc);
		fb_dealloc_cmap(&info->cmap);
		framebuffer_release(info);
		return rc;
	}
	q->info = info;
	q->fb_registered = true;
	pr_info("video: fb%d registered (%dx%d 32bpp at 0x%08lx)\n",
		info->node, Q20_XRES, Q20_YRES, q->fb.phys);
	return 0;
}

/*
 * ---- blank/unblank: pocket-sleep scanout stop (Boot #39, pocket_stop) ----
 *
 * Phase 3 stopped only the DSI host (DSI_CTRL &= ~7) while MDP kept timing a
 * video stream into it, then restored DSI_CTRL alone; the panel never got a
 * picture back.  This follows the CAF msm-3.4 order instead
 * (mdp4_dsi_video_off/on, mipi_dsi_off/on, msm_dss_io_8960.c):
 *
 *   level 1  MDP timing generator off (MDP + 0xE0000 = 0, 20 ms); on unblank
 *            the generator is switched back on.  PLL, PHY and host stay up.
 *   level 2  level 1, then every DSI1 register is saved, the PLL is switched
 *            off (PLL_CTRL_0 = 0), the host disabled (DSI_CTRL = 0) and the
 *            PHY powered down as mipi_dsi_phy_ctrl(0) does.  On unblank the
 *            saved values are written back in mipi_dsi_phy_init() order (PHY
 *            reset, regulator, strength/ctrl/lanes/timing, PLL dividers), the
 *            PLL is started and its ready bit polled, the host gets a soft
 *            reset and its registers back, then DSI_CTRL, then the timing
 *            generator.  The values are BB10's own, read back live.
 *
 * The panel gets no command either way.  Default pocket_stop = 0 keeps the
 * old behaviour (blank does nothing; q5-pwrkeyd darkens the backlight).
 * blank_max_ms > 0 unblanks by itself as a safety net while testing.
 */
static const u16 q20_dsi_host_restore[] = {
	0x00c, 0x010, 0x014, 0x018, 0x020, 0x024, 0x028, 0x02c, 0x030, 0x034,
	0x038, 0x03c, 0x040, 0x050, 0x078, 0x07c, 0x080, 0x0a8, 0x0ac, 0x0c0,
	0x0c4, 0x0c8, 0x108, 0x10c, 0x118, 0x11c,
};

#define SAVED(o)	(q->dsi_saved[(o) / 4])

/*
 * A DCS short write (no parameter) through the command DMA while the video
 * engine runs.  The live host has DSI_CTRL b2 (command mode enable) set next
 * to video mode, so the command DMA is inserted into the blanking period, as
 * CAF mipi_dsi_cmds_tx() does for video panels.  The normal command path
 * (q20_fb_dsi_tx) waits for the whole host to be idle, which never happens
 * in video mode, so this waits only for the command engine and DMA.
 */
static int q20_fb_dsi_vdcs(u8 dcs, unsigned int wait_ms)
{
	struct q20_fb_dev *q = &q20fb;
	u32 hdr = DSI_HDR_LAST | DSI_HDR_DTYPE(DT_DCS_WRITE) | DSI_HDR_DATA1(dcs);
	unsigned int before = q->n_dsi_dma;
	unsigned long end;
	int t;
	u32 st;

	for (t = 0; t < 50 && (dsi_r(DSI_STATUS) & 3); t++)
		usleep_range(1000, 1200);
	memcpy(q->cmd.virt, &hdr, 4);
	wmb();
	st = dsi_r(DSI_INT_CTRL);
	if (st & DSI_INT_DMA_DONE)		/* stale "done": acknowledge it */
		dsi_w((st & DSI_INT_MASKS) | DSI_INT_DMA_DONE, DSI_INT_CTRL);
	dsi_w(q->cmd.phys, DSI_DMA_CMD_OFFSET);
	dsi_w(4, DSI_DMA_CMD_LENGTH);
	dsi_w(1, DSI_CMD_DMA_TRIGGER);
	end = jiffies + msecs_to_jiffies(100);
	for (;;) {
		st = dsi_r(DSI_INT_CTRL);
		if (st & DSI_INT_DMA_DONE) {
			dsi_w((st & DSI_INT_MASKS) | DSI_INT_DMA_DONE, DSI_INT_CTRL);
			break;
		}
		if (q->n_dsi_dma != before)	/* the ISR took it */
			break;
		if (!time_before(jiffies, end)) {
			q->n_vdcs_fail++;
			pr_err("pocket: DCS %02Xh: no DMA done in 100 ms: STATUS 0x%x INT 0x%x ACK 0x%x\n",
			       dcs, dsi_r(DSI_STATUS), st, dsi_r(DSI_ACK_ERR_STATUS));
			return -ETIMEDOUT;
		}
		usleep_range(200, 300);
	}
	q->n_vdcs++;
	if (wait_ms)
		msleep(wait_ms);
	return 0;
}

static void q20_fb_panel_sleep_in(struct q20_fb_dev *q)
{
	int a = q20_fb_dsi_vdcs(0x28, 20);	/* Display Off */
	int b = q20_fb_dsi_vdcs(0x10, 120);	/* Sleep In */

	q->panel_asleep = true;
	pr_info("pocket: panel Display Off %d, Sleep In %d\n", a, b);
}

static void q20_fb_panel_wake(struct q20_fb_dev *q)
{
	int a = q20_fb_dsi_vdcs(0x11, 120);	/* Sleep Out */
	int b = q20_fb_dsi_vdcs(0x29, 20);	/* Display On */

	q->panel_asleep = false;
	pr_info("pocket: panel Sleep Out %d, Display On %d\n", a, b);
}

static void q20_fb_dsi_down(struct q20_fb_dev *q)
{
	unsigned int i;

	for (i = 0; i < Q20_DSI_SAVE_N; i++)
		q->dsi_saved[i] = dsi_r(i * 4);
	dsi_w(0, DSI_PLL_CTRL(0));		/* mipi_dsi_clk_disable: PLL off */
	dsi_w(0, DSI_CTRL);			/* "disable dsi engine" */
	dsi_w(0x05f, DSI_PLL_CTRL(5));		/* mipi_dsi_phy_ctrl(0) */
	dsi_w(0x02, DSI_PHY_REG(0));
	dsi_w(0x00, DSI_PHY_CTRL(0));
	dsi_w(0x7f, DSI_PHY_CTRL(1));
	dsi_w(0, DSI_CLK_CTRL);
}

static int q20_fb_dsi_up(struct q20_fb_dev *q)
{
	unsigned int i, o;
	int t;

	dsi_w(0x050, DSI_PLL_CTRL(5));		/* mipi_dsi_phy_ctrl(1) */
	dsi_w(1, DSI_PHY_SW_RESET);		/* mipi_dsi_phy_init() */
	udelay(10);
	dsi_w(0, DSI_PHY_SW_RESET);
	for (i = 0; i < 5; i++)			/* regulator */
		dsi_w(SAVED(DSI_PHY_REG(i)), DSI_PHY_REG(i));
	for (o = 0x300; o < 0x500; o += 4)	/* lanes, timing, ctrl, strength, cal */
		dsi_w(SAVED(o), o);
	for (i = 1; i < 20; i++)		/* PLL dividers */
		dsi_w(SAVED(DSI_PLL_CTRL(i)), DSI_PLL_CTRL(i));
	dsi_w(SAVED(DSI_PLL_CTRL(0)) & ~1u, DSI_PLL_CTRL(0));
	dsi_w(SAVED(DSI_PLL_CTRL(0)) | 1u, DSI_PLL_CTRL(0));	/* mipi_dsi_clk_enable */
	for (t = 0; t < 1000 && !(dsi_r(DSI_PLL_STATUS) & 1); t++)
		udelay(10);
	if (!(dsi_r(DSI_PLL_STATUS) & 1)) {
		q->n_pll_fail++;
		pr_err("pocket: DSI PLL not ready after 10 ms (PLL_STATUS 0x%x)\n",
		       dsi_r(DSI_PLL_STATUS));
		return -ETIMEDOUT;
	}
	dsi_w(1, DSI_SOFT_RESET);		/* mipi_dsi_sw_reset */
	dsi_w(0, DSI_SOFT_RESET);
	for (i = 0; i < ARRAY_SIZE(q20_dsi_host_restore); i++)
		dsi_w(SAVED(q20_dsi_host_restore[i]), q20_dsi_host_restore[i]);
	dsi_w(SAVED(DSI_CTRL), DSI_CTRL);
	return 0;
}

/*
 * panel_off: the whole panel off while blank, as BB10's displayHAL-rainier.so
 * does it: Display Off, Sleep In, video off, the +/-5 V supply (LM3585) off,
 * deep standby, reset low.  Unblank powers it up and programs it from reset.
 * Commands go out in low power with the video engine off.  The DSI PLL and PHY
 * stay up: q20_fb_dsi_down() + _up() leaves a link on which the panel no longer
 * hears high-speed packets.  Checked from userspace first
 * (tools/hardware-probe/panel/q5-panel.py, picture confirmed by eye).
 *
 * Only for the JDI panel of the Q5.  BB10 tells the makes apart by register A1h,
 * which reads as zeros from here (and holds the serial number), so this looks at
 * B6h instead: x2 E3 on the JDI panel; BB10 writes 32 65 to the AUO one.
 */
#define Q5_LM3585_ADDR		0x31
#define Q5_LM3585_EN		0x01	/* b0..b3 supply, b4 panel dims the light, b5 light */
#define Q5_LM3585_EN_ON		0x2f
#define Q5_LM3585_CABC		0x10
#define Q5_LM3585_MV5000	6	/* 4400 mV + 100 mV per step */

static int q5_bl_rd(struct q20_fb_dev *q, u8 reg)
{
	union i2c_smbus_data d;
	int rc = i2c_smbus_xfer(q->bl_i2c, Q5_LM3585_ADDR, 0, I2C_SMBUS_READ,
				reg, I2C_SMBUS_BYTE_DATA, &d);

	return rc < 0 ? rc : d.byte;
}

static int q5_bl_wr(struct q20_fb_dev *q, u8 reg, u8 val)
{
	union i2c_smbus_data d = { .byte = val };
	int rc, n;

	for (n = 0; n < 3; n++) {
		rc = i2c_smbus_xfer(q->bl_i2c, Q5_LM3585_ADDR, 0, I2C_SMBUS_WRITE,
				    reg, I2C_SMBUS_BYTE_DATA, &d);
		if (rc >= 0)
			return 0;
	}
	pr_err("panel: LM3585 write 0x%02x: %d\n", reg, rc);
	return rc;
}

static struct i2c_adapter *q5_bl_adapter(void)
{
	struct i2c_adapter *a;
	int n;

	for (n = 0; n < 16; n++) {
		a = i2c_get_adapter(n);
		if (!a)
			continue;
		if (a->dev.parent && !strncmp(dev_name(a->dev.parent), "16180000.", 9))
			return a;
		i2c_put_adapter(a);
	}
	return NULL;
}

/* One packet from the command buffer; 0 once the DMA is done. */
static int q5_panel_dma(struct q20_fb_dev *q, unsigned int len)
{
	int t;

	wmb();
	dsi_w((dsi_r(DSI_INT_CTRL) & DSI_INT_MASKS) | DSI_INT_DMA_DONE, DSI_INT_CTRL);
	dsi_w(q->cmd.phys, DSI_DMA_CMD_OFFSET);
	dsi_w(len, DSI_DMA_CMD_LENGTH);
	dsi_w(1, DSI_CMD_DMA_TRIGGER);
	for (t = 0; t < 200; t++) {
		if (dsi_r(DSI_INT_CTRL) & DSI_INT_DMA_DONE)
			return 0;
		usleep_range(200, 300);
	}
	q->n_vdcs_fail++;
	return -ETIMEDOUT;
}

static int q5_panel_dcs(struct q20_fb_dev *q, u8 dcs)
{
	u32 hdr = DSI_HDR_LAST | DSI_HDR_DTYPE(DT_DCS_WRITE) | DSI_HDR_DATA1(dcs);

	memcpy(q->cmd.virt, &hdr, 4);
	return q5_panel_dma(q, 4);
}

static int q5_panel_gen(struct q20_fb_dev *q, const u8 *data, unsigned int n)
{
	u32 hdr = DSI_HDR_LAST | DSI_HDR_LONG | DSI_HDR_DTYPE(DT_GEN_LWRITE) | DSI_HDR_WC(n);
	unsigned int len = ALIGN(4 + n, 4);

	memset(q->cmd.virt, 0xff, len);
	memcpy(q->cmd.virt, &hdr, 4);
	memcpy(q->cmd.virt + 4, data, n);
	return q5_panel_dma(q, len);
}
#define q5_panel_seq(q, ...) ({ static const u8 d_[] = { __VA_ARGS__ }; \
				q5_panel_gen(q, d_, sizeof(d_)); })

static void q5_panel_video_off(struct q20_fb_dev *q)
{
	mdp_w(0, MDP_DSI_VIDEO_EN);
	msleep(50);
	dsi_w(q->ctrl_saved & ~BIT(1), DSI_CTRL);	/* command mode only */
	dsi_w(q->dma_ctrl_saved | BIT(26), DSI_CMD_DMA_CTRL);
	usleep_range(5000, 6000);
}

static void q5_panel_video_on(struct q20_fb_dev *q)
{
	dsi_w(1, DSI_SOFT_RESET);
	dsi_w(0, DSI_SOFT_RESET);
	dsi_w(q->dma_ctrl_saved, DSI_CMD_DMA_CTRL);
	dsi_w(q->ctrl_saved, DSI_CTRL);
	usleep_range(5000, 6000);
	mdp_w(q->tg_saved, MDP_DSI_VIDEO_EN);
}

static bool q5_panel_is_jdi(struct q20_fb_dev *q)
{
	u32 hdr[2] = {
		DSI_HDR_LAST | DSI_HDR_DTYPE(DT_MAX_PKTSIZE) | DSI_HDR_DATA1(2),
		DSI_HDR_LAST | DSI_HDR_BTA | DSI_HDR_DTYPE(DT_GEN_READ1) | DSI_HDR_DATA1(0xb6),
	};
	u32 v = 0;
	int n;

	for (n = 0; n < 3; n++) {
		q5_panel_seq(q, 0xb0, 0x00);
		memcpy(q->cmd.virt, &hdr[0], 4);
		q5_panel_dma(q, 4);
		memcpy(q->cmd.virt, &hdr[1], 4);
		q5_panel_dma(q, 4);
		usleep_range(5000, 6000);
		v = dsi_r(DSI_RDBK_DATA0);
		dsi_w(1, DSI_SOFT_RESET);
		dsi_w(0, DSI_SOFT_RESET);
		if (v >> 24 == 0x12)		/* generic short read, 2 bytes */
			return ((v >> 8) & 0xff) == 0xe3;
	}
	return false;
}

/* 0: the panel is off.  Negative: nothing changed, the picture runs. */
static int q5_panel_power_off(struct q20_fb_dev *q)
{
	void __iomem *rst = q->tlmm + TLMM_IN_OUT(Q20_GPIO_LCD_RESET);
	int en;

	if (q->panel_unfit)
		return -ENODEV;
	if (!q->bl_i2c)
		q->bl_i2c = q5_bl_adapter();
	if (!q->bl_i2c)
		return -EPROBE_DEFER;
	en = q5_bl_rd(q, Q5_LM3585_EN);
	if (en < 0 || (en & ~Q5_LM3585_CABC) != Q5_LM3585_EN_ON ||
	    readl_relaxed(q->tlmm + TLMM_CFG(Q20_GPIO_LCD_RESET)) != 0x2c0 ||
	    !(readl_relaxed(rst) & BIT(1)) || !mdp_r(MDP_DSI_VIDEO_EN)) {
		pr_warn("panel: not in the expected state (LM3585 0x%x): left on\n", en);
		return -EIO;
	}
	q->bl_saved[0] = q5_bl_rd(q, 0x02);
	q->bl_saved[1] = q5_bl_rd(q, 0x03);
	q->bl_saved[2] = q5_bl_rd(q, 0x08);
	if (q->bl_saved[0] < 0 || q->bl_saved[1] < 0 || q->bl_saved[2] < 0)
		return -EIO;
	q->tg_saved = mdp_r(MDP_DSI_VIDEO_EN);
	q->ctrl_saved = dsi_r(DSI_CTRL);
	q->dma_ctrl_saved = dsi_r(DSI_CMD_DMA_CTRL);

	q5_panel_video_off(q);
	if (!q->panel_jdi) {
		q->panel_jdi = q5_panel_is_jdi(q);
		if (!q->panel_jdi) {
			q->panel_unfit = true;
			q5_panel_seq(q, 0xb0, 0x03);
			q5_panel_video_on(q);
			pr_warn("panel: not identified as the JDI panel: panel_off not used\n");
			return -ENODEV;
		}
	}
	q5_panel_dcs(q, 0x28);
	msleep(80);
	q5_panel_dcs(q, 0x10);
	msleep(80);
	/* light, charge pump, negative, bias, positive supply */
	en &= ~(0x20 | Q5_LM3585_CABC);
	q5_bl_wr(q, Q5_LM3585_EN, en);
	usleep_range(1000, 1500);
	q5_bl_wr(q, Q5_LM3585_EN, en &= ~0x04);
	usleep_range(1000, 1500);
	q5_bl_wr(q, Q5_LM3585_EN, en &= ~0x02);
	msleep(100);
	q5_bl_wr(q, Q5_LM3585_EN, en &= ~0x08);
	usleep_range(1000, 1500);
	q5_bl_wr(q, Q5_LM3585_EN, 0);
	msleep(100);
	q5_panel_seq(q, 0xb0, 0x00);
	q5_panel_seq(q, 0xb1, 0x01);		/* deep standby */
	writel_relaxed(0, rst);
	mb();
	return 0;
}

static int q5_panel_power_on(struct q20_fb_dev *q)
{
	void __iomem *rst = q->tlmm + TLMM_IN_OUT(Q20_GPIO_LCD_RESET);
	unsigned int fail = q->n_vdcs_fail;
	int rc = 0;

	writel_relaxed(0, rst);
	mb();
	usleep_range(4000, 5000);
	writel_relaxed(BIT(1), rst);
	mb();

	/* supply up at 4.4 V, the light off, then 5.0 V */
	rc |= q5_bl_wr(q, 0x02, 0);
	rc |= q5_bl_wr(q, 0x03, 0);
	rc |= q5_bl_wr(q, 0x0a, 0);
	rc |= q5_bl_wr(q, 0x08, 0x0a);
	rc |= q5_bl_wr(q, Q5_LM3585_EN, 0x01);
	msleep(9);
	rc |= q5_bl_wr(q, Q5_LM3585_EN, 0x09);
	msleep(100);
	rc |= q5_bl_wr(q, Q5_LM3585_EN, 0x0b);
	usleep_range(1000, 1500);
	rc |= q5_bl_wr(q, Q5_LM3585_EN, 0x0f);
	usleep_range(5000, 6000);
	rc |= q5_bl_wr(q, 0x0a, Q5_LM3585_MV5000);
	msleep(10);

	/* cascade_panel_program() of displayHAL-rainier.so, JDI */
	q5_panel_seq(q, 0xb0, 0x00);
	q5_panel_seq(q, 0xe4, 0x00, 0x00, 0x00, 0x00, 0x08);
	q5_panel_seq(q, 0xd0, 0x45, 0x45, 0x71);
	usleep_range(1000, 1500);
	q5_panel_dcs(q, 0x11);
	msleep(25);
	q5_panel_seq(q, 0xd0, 0x52, 0x4a);
	q5_panel_seq(q, 0xb9, 0x02, 0x00, 0x76, 0x00, 0xba, 0xbb, 0xbf, 0xcc, 0xe3, 0x46, 0x81, 0x31);
	q5_panel_seq(q, 0xbd, 0xff, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0xfe, 0x80, 0x20, 0x00, 0x00);
	q5_panel_seq(q, 0xbe, 0xff, 0x0f, 0x00, 0x18, 0x04, 0x04, 0x00, 0x5d);
	q5_panel_seq(q, 0xb0, 0x03);
	msleep(20);
	q5_panel_dcs(q, 0x29);
	q5_panel_video_on(q);
	msleep(50);

	/*
	 * The light, without Q5_LM3585_CABC: BB10 lets the panel dim it, but
	 * after a reset the panel's own brightness is 0 and nothing is lit.
	 */
	rc |= q5_bl_wr(q, 0x02, q->bl_saved[0]);
	rc |= q5_bl_wr(q, 0x03, q->bl_saved[1]);
	rc |= q5_bl_wr(q, 0x08, q->bl_saved[2]);
	rc |= q5_bl_wr(q, Q5_LM3585_EN, Q5_LM3585_EN_ON);
	return rc || q->n_vdcs_fail != fail ? -EIO : 0;
}

static void q20_fb_do_unblank(struct q20_fb_dev *q)
{
	int rc = 0;

	if (!q->blank_level && !q->panel_asleep)
		return;
	if (q->blank_level == 3) {
		rc = q5_panel_power_on(q);
		if (rc) {	/* once more from the reset */
			q5_panel_video_off(q);
			rc = q5_panel_power_on(q);
		}
	} else if (q->blank_level == 2) {
		rc = q20_fb_dsi_up(q);
		if (rc)		/* one more try from the top */
			rc = q20_fb_dsi_up(q);
	}
	if (q->blank_level && q->blank_level != 3)
		mdp_w(q->tg_saved, MDP_DSI_VIDEO_EN);
	if (q->panel_asleep) {
		msleep(20);	/* a few frames of video before Sleep Out */
		q20_fb_panel_wake(q);
	}
	q->n_unblank++;
	pr_info("pocket: unblank level %d rc %d: DSI_CTRL 0x%x STATUS 0x%x PLL 0x%x DLN0_ERR 0x%x TG %d\n",
		q->blank_level, rc, dsi_r(DSI_CTRL), dsi_r(DSI_STATUS),
		dsi_r(DSI_PLL_STATUS), dsi_r(DSI_DLN0_PHY_ERR),
		mdp_r(MDP_DSI_VIDEO_EN));
	q->blank_level = 0;
}

static void q20_fb_unblank_fn(struct work_struct *work)
{
	struct q20_fb_dev *q = &q20fb;

	mutex_lock(&q->lock);
	if (q->blank_level)
		pr_warn("pocket: blank_max_ms reached, unblanking\n");
	q20_fb_do_unblank(q);
	mutex_unlock(&q->lock);
}

static int q20_fb_blank(int blank, struct fb_info *info)
{
	struct q20_fb_dev *q = &q20fb;
	int level = clamp(q20_fb_pocket_stop, 0, 2);

	if (!q->video_on)
		return 0;
	if (blank == FB_BLANK_UNBLANK) {
		cancel_delayed_work_sync(&q->unblank_work);
		mutex_lock(&q->lock);
		q20_fb_do_unblank(q);
		mutex_unlock(&q->lock);
		return 0;
	}
	mutex_lock(&q->lock);
	if (q->blank_level || q->panel_asleep ||
	    (!level && !q20_fb_panel_sleep && !q5_fb_panel_off)) {
		mutex_unlock(&q->lock);
		return 0;
	}
	if (q5_fb_panel_off && !q5_panel_power_off(q)) {
		level = 3;
		goto done;
	}
	if (q20_fb_panel_sleep)
		q20_fb_panel_sleep_in(q);	/* while the video still runs */
	if (level) {
		q->tg_saved = mdp_r(MDP_DSI_VIDEO_EN);
		mdp_w(0, MDP_DSI_VIDEO_EN);	/* mdp4_dsi_video_tg_off */
		msleep(20);
		if (level >= 2)
			q20_fb_dsi_down(q);
	}
done:
	q->blank_level = level;
	q->n_blank++;
	pr_info("pocket: blank level %d panel_sleep %d (TG was %d)\n", level,
		q->panel_asleep, q->tg_saved);
	mutex_unlock(&q->lock);
	if (q20_fb_blank_max_ms > 0)
		schedule_delayed_work(&q->unblank_work,
				      msecs_to_jiffies(q20_fb_blank_max_ms));
	return 0;
}

/* For rainier_sleep.c: true = nothing reads the framebuffer, DDR may stop */
bool rainier_fb_scanout_off(void);
bool rainier_fb_scanout_off(void)
{
	/* unblank starts the timing generator before it clears blank_level */
	return q20fb.video_on && READ_ONCE(q20fb.blank_level) > 0 &&
	       !mdp_r(MDP_DSI_VIDEO_EN);
}

static int q20_fb_step_psleep(void)
{
	if (!q20fb.video_on)
		return -ENODEV;
	q20_fb_panel_sleep_in(&q20fb);
	return 0;
}

static int q20_fb_step_pwake(void)
{
	if (!q20fb.video_on)
		return -ENODEV;
	q20_fb_panel_wake(&q20fb);
	return 0;
}

static const struct q20_fb_step {
	const char *name;
	int (*fn)(void);
	bool soft;	/* a failure is logged and the chain goes on */
} q20_fb_steps[] = {
	{ "snap",	q20_fb_step_snap },
	{ "clk",	q20_fb_step_clk },
	{ "smmu",	q20_fb_step_smmu },
	{ "smmu-ro",	q20_fb_step_smmu_ro },
	{ "dsi",	q20_fb_step_dsi },
	{ "ulps-exit",	q20_fb_step_ulps_exit },
	{ "mdp",	q20_fb_step_mdp },
	{ "mdp-reset",	q20_fb_step_mdp_reset },
	{ "bars",	q20_fb_step_bars },
	{ "frame",	q20_fb_step_frame },
	{ "rddpm",	q20_fb_step_rddpm, true },
	{ "id",		q20_fb_step_id, true },
	{ "window",	q20_fb_step_window },
	{ "reset",	q20_fb_step_reset },
	{ "panel-init",	q20_fb_step_panel_init },
	{ "sleepout",	q20_fb_step_sleepout },
	{ "dispon",	q20_fb_step_dispon },
	{ "fb",		q20_fb_step_fb },
	{ "auto",	q20_fb_step_auto },
	{ "noauto",	q20_fb_step_noauto },
	{ "te",		q20_fb_step_te },
	{ "video",	q20_fb_step_video },
	{ "psleep",	q20_fb_step_psleep },	/* video mode: Display Off + Sleep In */
	{ "pwake",	q20_fb_step_pwake },	/* video mode: Sleep Out + Display On */
};

#define Q20_CHAIN_TAKEOVER	"clk+smmu+dsi+mdp+bars+frame+rddpm+fb"
#define Q20_CHAIN_REINIT	"clk+smmu+dsi+reset+panel-init+mdp+bars+frame+dispon+rddpm+fb"
#define Q20_CHAIN_VIDEO		"clk+smmu+bars+video"

static const struct q20_fb_step *q20_fb_find(const char *name, size_t len)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(q20_fb_steps); i++)
		if (strlen(q20_fb_steps[i].name) == len &&
		    !strncmp(q20_fb_steps[i].name, name, len))
			return &q20_fb_steps[i];
	return NULL;
}

/* Every name is checked before the first step runs. */
static int q20_fb_run(const char *chain)
{
	struct q20_fb_dev *q = &q20fb;
	const struct q20_fb_step *s;
	const char *p;
	size_t len;
	int rc = 0;

	if (!strcmp(chain, "takeover"))
		chain = Q20_CHAIN_TAKEOVER;
	else if (!strcmp(chain, "reinit"))
		chain = Q20_CHAIN_REINIT;
	else if (!strcmp(chain, "video"))
		chain = Q20_CHAIN_VIDEO;
	for (p = chain; *p; p += len) {
		p += strspn(p, "+, \n");
		len = strcspn(p, "+, \n");
		if (len && !q20_fb_find(p, len)) {
			pr_err("unknown step '%.*s' in '%s': nothing run\n", (int)len, p, chain);
			return -EINVAL;
		}
	}
	mutex_lock(&q->lock);
	pr_info("chain: %s\n", chain);
	for (p = chain; *p; p += len) {
		p += strspn(p, "+, \n");
		len = strcspn(p, "+, \n");
		if (!len)
			continue;
		s = q20_fb_find(p, len);
		pr_info("step %s: begin\n", s->name);
		strscpy(q->last_step, s->name, sizeof(q->last_step));
		q->last_rc = 1;		/* running */
		rc = s->fn();
		q->last_rc = rc;
		pr_info("step %s: %s (%d)\n", s->name, rc ? "FAILED" : "ok", rc);
		if (rc && !s->soft) {
			pr_err("chain stopped at step %s\n", s->name);
			break;
		}
		rc = 0;
	}
	mutex_unlock(&q->lock);
	return rc;
}

static void q20_fb_boot_fn(struct work_struct *work)
{
	q20_fb_run(q20fb.chain);
}

/* ---- sysfs ------------------------------------------------------------------------------ */

static ssize_t q20_fb_cmd_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	char chain[160];
	int rc;

	if (count >= sizeof(chain))
		return -EINVAL;
	memcpy(chain, buf, count);
	chain[count] = 0;
	strim(chain);
	rc = q20_fb_run(chain);
	return rc ? rc : count;
}

static ssize_t q20_fb_stats_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	struct q20_fb_dev *q = &q20fb;
	char lane[40] = "busy";

	/* the DSI registers only between steps, and only with their clock on */
	if (mutex_trylock(&q->lock)) {
		if (q->clk_ready && q20_fb_dsi_bus_on())
			scnprintf(lane, sizeof(lane), "0x%x/0x%x",
				  dsi_r(DSI_LANE_STATUS), dsi_r(DSI_LANE_CTRL));
		else
			strscpy(lane, "off", sizeof(lane));
		mutex_unlock(&q->lock);
	}
	return scnprintf(buf, PAGE_SIZE,
		"step=%s rc=%d clk=%d dsi=%d mdp=%d fb=%d auto=%d path=%s frames=%u ok=%u fail=%u mdp_irq=%u ov_done=%u dmap_done=%u underrun=%u dsi_irq=%u dsi_dma=%u dsi_mdp=%u dsi_err=%u cmd_ok=%u cmd_fail=%u last_mdp=0x%x last_dsi=0x%x err=0x%x/0x%x/0x%x/0x%x/0x%x rddpm=%d id=%d/%d storm=%d aborts=%d mdp_ver=0x%x stray=%u gfs=0x%x rst=0x%x lane=%s ulps_exit=%u/%u rehost=%u push=%u async=%u push_fail=%u/%u push_us=%u/%u/%u auto_skip=%u pushmode=%d swap=%d video=%d blank=%d/%u/%u pll_fail=%u panel_asleep=%d vdcs=%u/%u\n",
		q->last_step[0] ? q->last_step : "none", q->last_rc,
		q->clk_ready, q->dsi_ready, q->mdp_ready, q->fb_registered,
		q->auto_refresh, q->mdp_path ? "dma" : "ov",
		q->frames, q->frame_ok, q->frame_fail,
		q->n_mdp_irq, q->n_ov_done, q->n_dmap_done, q->n_underrun,
		q->n_dsi_irq, q->n_dsi_dma, q->n_dsi_mdp, q->n_dsi_err,
		q->cmd_ok, q->cmd_fail, q->last_mdp_st, q->last_dsi_st,
		q->err_ack, q->err_timeout, q->err_fifo, q->err_status, q->err_dln0,
		q->rddpm, q->id1, q->id2, q->irq_storm, q20_fb_aborted,
		q->mdp_version, q->n_dsi_stray, mm_r(MM_MDP_GFS_CTL),
		mm_r(MM_SW_RESET_CORE), lane, q->ulps_exit_ok, q->ulps_exit_fail,
		q->rehost, q->n_push, q->n_push_async, q->n_push_fail, q->n_push_recover,
		q->push_us_last,
		q->n_push > q->n_push_fail ?
			(unsigned int)div_u64(q->push_us_sum, q->n_push - q->n_push_fail) : 0,
		q->push_us_max, q->n_auto_skip, q->push_mode, q->mdp_swap,
		q->video_on, q->blank_level, q->n_blank, q->n_unblank, q->n_pll_fail, q->panel_asleep, q->n_vdcs, q->n_vdcs_fail);
}

static DEVICE_ATTR(cmd, S_IWUSR, NULL, q20_fb_cmd_store);
static DEVICE_ATTR(stats, S_IRUGO, q20_fb_stats_show, NULL);

/* ---- init ---------------------------------------------------------------------------------- */

static char q20_fb_mode[160] __initdata = "off";

static int __init q20_fb_setup(char *p)
{
	if (!p || !*p || strlen(p) >= sizeof(q20_fb_mode))
		return -EINVAL;
	strscpy(q20_fb_mode, p, sizeof(q20_fb_mode));
	return 0;
}
early_param("q20_fb", q20_fb_setup);

/*
 * kexec: the next kernel takes over a running picture (the video chain), as
 * this one did from BB10. The scanout stays on; a blanked panel is woken.
 */
static int q20_fb_reboot(struct notifier_block *nb, unsigned long code, void *cmd)
{
	struct q20_fb_dev *q = &q20fb;

	if (!kexec_in_progress || !q->video_on)
		return NOTIFY_DONE;
	cancel_delayed_work_sync(&q->unblank_work);
	mutex_lock(&q->lock);
	q20_fb_do_unblank(q);
	mutex_unlock(&q->lock);
	return NOTIFY_DONE;
}

static struct notifier_block q20_fb_reboot_nb = {
	.notifier_call = q20_fb_reboot,
};

static int __init q20_fb_init(void)
{
	struct q20_fb_dev *q = &q20fb;
	int rc;

		if (!strcmp(q20_fb_mode, "off")) {
		pr_info("off (q20_fb=takeover|reinit|snap|manual|<steps> to use the panel)\n");
		return 0;
	}
	mutex_init(&q->lock);
	{
		struct device_node *np = of_find_compatible_node(NULL, NULL, "blackberry,rainier-fb");
		if (np) {
			rainier_mdp_irq = of_irq_get_byname(np, "mdp");
			rainier_dsi1_irq = of_irq_get_byname(np, "dsi1");
			of_node_put(np);
			pr_info("DT irqs: mdp=%d dsi1=%d\n", rainier_mdp_irq, rainier_dsi1_irq);
		}
	}
	spin_lock_init(&q->irq_lock);
	init_waitqueue_head(&q->wq);
	INIT_DELAYED_WORK(&q->boot_work, q20_fb_boot_fn);
	INIT_DELAYED_WORK(&q->refresh_work, q20_fb_refresh_fn);
	INIT_DELAYED_WORK(&q->unblank_work, q20_fb_unblank_fn);
	INIT_WORK(&q->push_work, q20_fb_push_fn);
	q->push_wq = create_singlethread_workqueue("q20fb_push");
	if (!q->push_wq)
		pr_err("no push work queue: Q20FB_IOC_PUSH will fail\n");
	q->rddpm = q->id1 = q->id2 = -1;
	q->burst_start = jiffies;

	rc = q20_fb_map();
	if (!rc)
		rc = q20_fb_buf_alloc(&q->fb, Q20_BUF_ORDER);
	if (!rc)
		rc = q20_fb_buf_alloc(&q->shadow, Q20_BUF_ORDER);
	if (!rc)
		rc = q20_fb_buf_alloc(&q->cmd, 0);
	if (rc) {
		pr_err("cannot map or allocate (%d): nothing done\n", rc);
		return 0;
	}
	q->pdev = platform_device_register_simple("q20-fb", -1, NULL, 0);
	if (IS_ERR(q->pdev)) {
		pr_err("platform device: %ld\n", PTR_ERR(q->pdev));
		return 0;
	}
	if (device_create_file(&q->pdev->dev, &dev_attr_cmd) ||
	    device_create_file(&q->pdev->dev, &dev_attr_stats))
		pr_err("sysfs files missing\n");

	/* "external abort on non-linefetch" and "imprecise external abort" */
	hook_fault_code(8, q20_fb_abort_sync, SIGBUS, 0,
			"external abort on non-linefetch");
	hook_fault_code(22, q20_fb_abort_async, SIGBUS, 0,
			"imprecise external abort");

	pr_info("q20_fb=%s: frame buffer 0x%08lx, RGB888 copy 0x%08lx, command buffer 0x%08lx\n",
		q20_fb_mode, q->fb.phys, q->shadow.phys, q->cmd.phys);
	if (!strcmp(q20_fb_mode, "manual"))
		return 0;
	register_reboot_notifier(&q20_fb_reboot_nb);
	strscpy(q->chain, q20_fb_mode, sizeof(q->chain));
	schedule_delayed_work(&q->boot_work,
			      msecs_to_jiffies(q20_fb_delay_ms < 0 ? 0 : q20_fb_delay_ms));
	pr_info("chain '%s' starts in %d ms\n", q->chain, q20_fb_delay_ms);
	return 0;
}
late_initcall(q20_fb_init);
