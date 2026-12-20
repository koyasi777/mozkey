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
        || !(2..=8).contains(&q.surfaces.len())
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

fn run() -> Result<(), ()> {
    let mut args = std::env::args_os().skip(1);
    let dir = PathBuf::from(args.next().ok_or(())?);
    if args.next().is_some() || !dir.is_absolute() {
        return Err(());
    }
    let opts = RuntimeOptions {
        device: DeviceMode::Cpu,
        ..RuntimeOptions::default()
    };
    let mut rt = DirectRuntime::open(&dir, opts).map_err(|_| ())?;
    let mut out = io::BufWriter::new(io::stdout().lock());
    send(
        &mut out,
        json!({"version":VERSION,"event":"ready","model":DirectRuntime::MODEL,
                         "backend":rt.backend_name()}),
    )?;
    let mut input = io::stdin().lock();
    let mut buf = Vec::with_capacity(MAX_FRAME + 1);
    loop {
        buf.clear();
        let n = input
            .by_ref()
            .take((MAX_FRAME + 1) as u64)
            .read_until(b'\n', &mut buf)
            .map_err(|_| ())?;
        if n == 0 {
            return Ok(());
        }
        let q = decode(&buf).ok_or(())?;
        let texts: Vec<&str> = q.surfaces.iter().map(String::as_str).collect();
        let scores = rt.score_surfaces(&q.context, &texts).map_err(|_| ())?;
        send(
            &mut out,
            json!({"version":VERSION,"id":q.id,"surfaces":q.surfaces,"scores":scores}),
        )?;
    }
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
        let dir = PathBuf::from(std::env::var_os("MOZKEY_NANO_DIR").unwrap());
        for file in ["lexicon.dict", "english.dat"] {
            assert!(!dir.join(file).try_exists().unwrap());
        }
        let mut rt = DirectRuntime::open(
            &dir,
            RuntimeOptions {
                device: DeviceMode::Cpu,
                ..RuntimeOptions::default()
            },
        )
        .unwrap();
        let surfaces = ["写真を撮る", "写真を取る"];
        let scores = rt.score_surfaces("", &surfaces).unwrap();
        assert_eq!(scores.len(), surfaces.len());
        assert!(scores.iter().all(|score| score.is_finite()));
        rt.score_surfaces("食事の", &["橋", "箸"]).unwrap();
        assert_eq!(rt.score_surfaces("", &surfaces).unwrap(), scores);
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
                json!(["甲", "乙", "丙", "丁", "戊", "己", "庚", "辛", "壬"]),
            ),
        ] {
            let mut bad = req.clone();
            bad[k] = v;
            assert!(decode(line(&bad.to_string()).as_bytes()).is_none());
        }
        assert!(decode(&vec![b' '; MAX_FRAME + 1]).is_none());
    }
}
