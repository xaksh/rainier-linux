"""Host checks for the Linux-to-Linux restart: the TrustZone block that goes
to the next kernel, and what q5-kexec hands to kexec_load."""

from pathlib import Path
import importlib.machinery
import importlib.util
import shutil
import struct
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
LOADER = REPO / "artifacts/upstream/bb2droid/bb10/loader"     # not in Git

C = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32;
#ifdef WITH_LOADER
#include "loader-crit.h"
#include "loader-handoff.h"
#endif
#include "rainier_tz_proto.h"
int main(void)
{
	struct q20z_block in, out;
	u8 raw[Q20Z_BYTES];
	unsigned int i;

	memset(&in, 0, sizeof(in)); memset(&out, 0, sizeof(out));
	in.counter = 0x89abcdef; in.tzbuf_pa = 0x8f6ff000;
	in.period_ms = 480000; in.left_ms = 479990; in.pid = 77;
	for (i = 0; i < Q20Z_H_BYTES; i++)
		in.h[i] = 0xf0 ^ (7 * i);
	q20z_build(raw, &in);
	if (q20z_parse(raw, &out) != Q20Z_OK) return 1;
	if (out.counter != in.counter || out.tzbuf_pa != in.tzbuf_pa ||
	    out.period_ms != in.period_ms || out.left_ms != in.left_ms ||
	    out.pid != in.pid || memcmp(out.h, in.h, Q20Z_H_BYTES)) return 2;
	for (i = 0; i < Q20Z_BYTES; i++) {	/* any damage is seen */
		raw[i] ^= 1;
		if (q20z_parse(raw, &out) == Q20Z_OK) return 3;
		raw[i] ^= 1;
	}
#ifdef WITH_LOADER
	{
		struct ow_export x;
		unsigned char want[OWQ_BYTES];

		memset(&x, 0, sizeof(x));
		x.counter = in.counter; x.tzbuf_pa = in.tzbuf_pa; x.pid = in.pid;
		x.period_ns = 480000ull * 1000000;
		memcpy(x.h, in.h, Q20Z_H_BYTES);
		ow_q20z(want, &x, in.left_ms, 0);
		if (sizeof(want) != sizeof(raw) || memcmp(want, raw, sizeof(raw))) return 4;
	}
#endif
	return 0;
}
"""


def q5_kexec():
    loader = importlib.machinery.SourceFileLoader(
        "q5_kexec", str(REPO / "rootfs-overlay/usr/local/bin/q5-kexec"))
    module = importlib.util.module_from_spec(
        importlib.util.spec_from_loader("q5_kexec", loader))
    loader.exec_module(module)
    return module


class TzBlock(unittest.TestCase):
    def run_c(self, *flags):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "t.c").write_text(C)
            subprocess.run(["gcc", "-I", str(REPO / "kernel"), *flags, "-o", f"{d}/t",
                            f"{d}/t.c"], check=True)
            return subprocess.run([f"{d}/t"]).returncode

    @unittest.skipUnless(shutil.which("gcc"), "no gcc")
    def test_round_trip(self):
        self.assertEqual(self.run_c(), 0)

    @unittest.skipUnless(shutil.which("gcc") and LOADER.is_dir(), "no loader source")
    def test_same_bytes_as_handoff_loader(self):
        self.assertEqual(self.run_c("-DWITH_LOADER", "-I", str(LOADER),
                                    "-I", str(LOADER.parents[1] / "devices/rainier/bb10")), 0)


class Kexec(unittest.TestCase):
    def test_atags(self):
        raw = q5_kexec().atags("a=b c")
        self.assertEqual(struct.unpack_from("<2I", raw), (5, 0x54410001))
        size, tag = struct.unpack_from("<2I", raw, 20)
        self.assertEqual((size, tag), (4, 0x54410009))
        self.assertEqual(raw[28:36], b"a=b c\0\0\0")
        self.assertEqual(raw[36:], bytes(8))

    def test_refuses_other_files(self):
        with self.assertRaises(SystemExit):
            q5_kexec().check_image(bytes(4096))


if __name__ == "__main__":
    unittest.main()
