// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

use mitsume_ggml::{DeviceMode, DirectRuntime, RuntimeOptions};
use serde::Deserialize;
use serde_json::json;
use std::io::{self, BufRead, Read, Write};
use std::path::PathBuf;

const MAX_FRAME: usize = 8192;
const VERSION: u32 = 2;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Request {
    version: u32,
    id: u32,
    context: String,
    surfaces: Vec<String>,
}

fn decode(line: &[u8]) -> Option<Request> {
    if line.len() > MAX_FRAME || line.last() != Some(&b'\n') {
        return None;
    }
    let q: Request = serde_json::from_slice(line).ok()?;
    if q.version != VERSION
        || q.id == 0
        || q.context.chars().count() > 24
        || q.context.contains('\0')
        || !(2..=16).contains(&q.surfaces.len())
    {
        return None;
    }
    for (i, s) in q.surfaces.iter().enumerate() {
        if s.is_empty()
            || s.chars().count() > 64
            || s.contains(['\0', '\r', '\n'])
            || q.surfaces[..i].contains(s)
        {
            return None;
        }
    }
    Some(q)
}

fn send(out: &mut impl Write, msg: serde_json::Value) -> Result<(), ()> {
    let frame = serde_json::to_vec(&msg).map_err(|_| ())?;
    if frame.len() >= MAX_FRAME {
        return Err(());
    }
    out.write_all(&frame)
        .and_then(|_| out.write_all(b"\n"))
        .and_then(|_| out.flush())
        .map_err(|_| ())
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Continuation {
    version: u32,
    id: u32,
    reverse: bool,
}

fn receive(input: &mut impl BufRead, buf: &mut Vec<u8>) -> Result<bool, ()> {
    buf.clear();
    let n = input
        .by_ref()
        .take((MAX_FRAME + 1) as u64)
        .read_until(b'\n', buf)
        .map_err(|_| ())?;
    if n > MAX_FRAME || (n != 0 && buf.last() != Some(&b'\n')) {
        return Err(());
    }
    Ok(n != 0)
}

fn run() -> Result<(), ()> {
    let mut args = std::env::args_os().skip(1);
    let dir = PathBuf::from(args.next().ok_or(())?);
    if args.next().is_some() || !dir.is_absolute() {
        return Err(());
    }
    let opts = RuntimeOptions {
        device: DeviceMode::Cpu,
        n_threads: 4,
        ..RuntimeOptions::default()
    };
    let mut rt = DirectRuntime::open(&dir, opts).map_err(|_| ())?;
    let mut out = io::BufWriter::new(io::stdout().lock());
    send(
        &mut out,
        json!({"version":VERSION,"event":"ready","model":rt.name,
                         "backend":rt.backend}),
    )?;
    let mut input = io::stdin().lock();
    let mut buf = Vec::with_capacity(MAX_FRAME + 1);
    while receive(&mut input, &mut buf)? {
        let q = decode(&buf).ok_or(())?;
        // The parsed request owns its strings. Do not keep a second copy
        // in the reusable frame while waiting for a continuation or new job.
        #[cfg(target_os = "linux")]
        buf.fill(0);
        let texts: Vec<&str> = q.surfaces.iter().map(String::as_str).collect();
        let (forward, ids) = rt.forward(&q.context, &texts).map_err(|_| ())?;
        let scores = if ids.is_empty() {
            forward
        } else {
            send(
                &mut out,
                json!({"version":VERSION,"id":q.id,"surfaces":q.surfaces,
                "scores":forward,"more":true}),
            )?;
            // The server owns the ticket. It can skip unnecessary work without
            // killing the model or leaving an unread frame on the pipe.
            if !receive(&mut input, &mut buf)? {
                return Ok(());
            }
            let next: Continuation = serde_json::from_slice(&buf).map_err(|_| ())?;
            if next.version != VERSION || next.id != q.id {
                return Err(());
            }
            if !next.reverse {
                continue;
            }
            rt.finish(&q.context, &texts, &forward, &ids)
                .map_err(|_| ())?
        };
        send(
            &mut out,
            json!({"version":VERSION,"id":q.id,"surfaces":q.surfaces,"scores":scores}),
        )?;
    }
    Ok(())
}

fn main() {
    // Never include input, paths or scoring diagnostics in error output.
    std::panic::set_hook(Box::new(|_| {}));
    if run().is_err() {
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    // Run explicitly against a staging directory containing only Nano's
    // scoring assets and notices. No model is required by the default tests.
    #[test]
    #[ignore = "requires MOZKEY_NANO_DIR with the dictionary-free Nano bundle"]
    fn scores_without_dictionaries() {
        check_model("MOZKEY_NANO_DIR", "mitsume-v1-nano");
        if std::env::var_os("MOZKEY_MEDIUM_DIR").is_some() {
            check_model("MOZKEY_MEDIUM_DIR", "mitsume-v1-medium");
        }
    }

    fn check_model(var: &str, model: &str) {
        let dir = PathBuf::from(std::env::var_os(var).unwrap());
        for file in ["lexicon.dict", "english.dat"] {
            assert!(!dir.join(file).try_exists().unwrap());
        }
        let mut rt = DirectRuntime::open(
            &dir,
            RuntimeOptions {
                device: DeviceMode::Cpu,
                n_threads: 4,
                ..RuntimeOptions::default()
            },
        )
        .unwrap();
        assert_eq!(rt.name, model);
        let surfaces = ["写真を撮る", "写真を取る"];
        let (scores, ids) = rt.forward("", &surfaces).unwrap();
        assert_eq!(scores.len(), surfaces.len());
        assert!(scores.iter().all(|score| score.is_finite()));
        rt.forward("食事の", &["橋", "箸"]).unwrap();
        assert_eq!(rt.forward("", &surfaces).unwrap(), (scores, ids));
        if model == "mitsume-v1-medium" {
            let (f, _) = rt.forward("", &surfaces).unwrap();
            assert_eq!(rt.finish("", &surfaces, &f, &[0, 1]).unwrap().len(), 2);
        }
        // Compare warm and cold scores, including an abandoned reverse pass,
        // shorter and longer contexts, and a return to the initial prefix.
        let alternate = ["休暇を撮る", "休暇を取る"];
        for (left, words) in [
            ("", surfaces),
            ("昨日", alternate),
            ("昨日は", surfaces),
            ("昨日", surfaces),
        ] {
            let mut cold = DirectRuntime::open(
                &dir,
                RuntimeOptions {
                    device: DeviceMode::Cpu,
                    n_threads: 4,
                    ..RuntimeOptions::default()
                },
            )
            .unwrap();
            let reference = cold.forward(left, &words).unwrap();
            let expected = if !reference.1.is_empty() {
                let final_scores = cold
                    .finish(left, &words, &reference.0, &reference.1)
                    .unwrap();
                Some(final_scores)
            } else {
                None
            };
            for changed in [alternate, surfaces] {
                let _ = rt.forward(left, &changed).unwrap();
                let current = rt.forward(left, &words).unwrap();
                assert_eq!(current, reference);
                if let Some(scores) = &expected {
                    assert_eq!(
                        &rt.finish(left, &words, &current.0, &current.1).unwrap(),
                        scores
                    );
                }
            }
        }
    }

    #[test]
    fn bounded_v2_batch() {
        let line = |s: &str| format!("{}\n", s);
        let req = json!({"version":2,"id":7,"context":"食事の","surfaces":["橋","箸"]});
        assert!(decode(line(&req.to_string()).as_bytes()).is_some());
        assert!(decode(req.to_string().as_bytes()).is_none());
        for (k, v) in [
            ("version", json!(1)),
            ("id", json!(0)),
            ("reading", json!("はし")),
            ("context", json!("あ".repeat(25))),
            ("surfaces", json!(["橋", "橋"])),
            ("surfaces", json!(["橋", ""])),
            ("surfaces", json!(["橋", "箸\n"])),
            ("surfaces", json!(["橋", "あ".repeat(65)])),
            ("surfaces", json!(["橋"])),
            (
                "surfaces",
                json!((0..17).map(|n| n.to_string()).collect::<Vec<_>>()),
            ),
        ] {
            let mut bad = req.clone();
            bad[k] = v;
            assert!(decode(line(&bad.to_string()).as_bytes()).is_none());
        }
        assert!(decode(&vec![b' '; MAX_FRAME + 1]).is_none());
    }
}
