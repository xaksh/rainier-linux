// SPDX-License-Identifier: MIT
//! Camera for the BlackBerry Q5 under Linux.
//!
//!   camera              the app: live preview, focus, photos
//!   photo [front] [-n]  one picture from the terminal (this program's other name)

mod cam;
mod gl;
mod isp;
mod save;
mod ui;
mod wl;

use cam::Camera;

const HELP: &str = "\
camera          live preview
  space, enter  take a photo          tap        focus there
  f, swipe      front or rear         v          last photo
  vol up, down  brighter, darker      esc, q     close
photo           one picture with the rear camera, without the app
photo front     with the front camera
photo -n        do not show it afterwards
Pictures go to ~/Pictures.";

fn photo(front: bool, show: bool) -> Result<(), String> {
    println!("Hold still...");
    let err = |e: std::io::Error| e.to_string();
    let mut c = Camera::open(front, false).map_err(err)?;
    c.settle(|_| ()).map_err(err)?;
    if !c.autofocus((0.5, 0.5), &mut |_| ()).map_err(err)? {
        println!("nothing to focus on in the middle, focused far");
    }
    // the white balance once more, with the picture sharp
    for _ in 0..4 {
        c.frame().map_err(err)?;
    }
    let shot = c.shoot().map_err(err)?;
    let focus = c.focus;
    drop(c);
    let e = shot.exposure;
    print!("Taken: 1/{:.0} s, gain {:.1}", 1.0 / e.seconds(shot.mode), e.gain as f32 / 256.0);
    println!("{}", if front { String::new() } else { format!(", focus {focus}") });
    let p = save::save(shot, ui::W, ui::VIEW_H)?;
    println!("Saved {}", p.path.display());
    if show && std::env::var_os("DISPLAY").is_some() {
        ui::show(&p.small).map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn main() {
    let mut args = std::env::args();
    let mut once = args.next().is_some_and(|n| n.rsplit('/').next() == Some("photo"));
    let (mut front, mut show) = (false, true);
    for a in args {
        match a.as_str() {
            "photo" => once = true,
            "front" => front = true,
            "rear" => front = false,
            "-n" => show = false,
            _ => {
                println!("{HELP}");
                std::process::exit(!matches!(a.as_str(), "-h" | "--help") as i32);
            }
        }
    }
    let r = if once { photo(front, show) } else { ui::run(front).map_err(|e| e.to_string()) };
    if let Err(e) = r {
        eprintln!("camera: {e}");
        std::process::exit(1);
    }
}
