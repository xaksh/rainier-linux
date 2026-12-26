// SPDX-License-Identifier: MIT
//! Develops a shot and writes the JPEG.

use crate::cam::Shot;
use crate::isp::{self, Scaler};
use jpeg_encoder::{ColorType, Encoder, SamplingFactor};
use std::ffi::CStr;
use std::path::PathBuf;

pub struct Photo {
    pub path: PathBuf,
    /// scaled for the screen, 0x00RRGGBB
    pub small: Vec<u32>,
}

fn stamp() -> String {
    unsafe {
        let now = libc::time(std::ptr::null_mut());
        let mut tm: libc::tm = std::mem::zeroed();
        libc::localtime_r(&now, &mut tm);
        let mut buf = [0u8; 32];
        libc::strftime(buf.as_mut_ptr().cast(), buf.len(), c"%Y%m%d-%H%M%S".as_ptr(), &tm);
        CStr::from_ptr(buf.as_ptr().cast()).to_string_lossy().into_owned()
    }
}

/// `sw` x `sh`: the size of `small`.
pub fn save(shot: Shot, sw: usize, sh: usize) -> Result<Photo, String> {
    let stamp = stamp();
    let (w, h, rgb) = isp::develop(shot.mode, &shot.raw, shot.balance);
    drop(shot);
    let dir = PathBuf::from(std::env::var_os("HOME").unwrap_or("/root".into())).join("Pictures");
    std::fs::create_dir_all(&dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let mut path = dir.join(format!("photo-{stamp}.jpg"));
    let mut n = 1;
    while path.exists() {
        n += 1;
        path = dir.join(format!("photo-{stamp}-{n}.jpg"));
    }
    // under another name until it is complete
    let part = path.with_extension("part");
    let write = || -> Result<(), Box<dyn std::error::Error>> {
        let mut e = Encoder::new_file(&part, 92)?;
        e.set_sampling_factor(SamplingFactor::F_2_2);
        e.encode(&rgb, w as u16, h as u16, ColorType::Rgb)?;
        std::fs::File::open(&part)?.sync_all()?;
        std::fs::rename(&part, &path)?;
        Ok(())
    };
    write().map_err(|e| {
        let _ = std::fs::remove_file(&part);
        format!("could not save: {e}")
    })?;
    let mut small = vec![0u32; sw * sh];
    // two by two first, or the scaling would skip pixels
    let q = (w / sw).max(1);
    Scaler::new(w / q, h / q, sw, sh, false).run(&mut small, |y, line| {
        for (x, o) in line.iter_mut().enumerate() {
            let mut s = [0u32; 3];
            for dy in 0..q {
                for dx in 0..q {
                    let i = ((y * q + dy) * w + x * q + dx) * 3;
                    for c in 0..3 {
                        s[c] += rgb[i + c] as u32;
                    }
                }
            }
            let a = (q * q) as u32;
            *o = (s[0] / a) << 16 | (s[1] / a) << 8 | s[2] / a;
        }
    });
    Ok(Photo { path, small })
}
