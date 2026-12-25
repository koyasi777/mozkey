// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

// Modified by Mozkey contributors: direct scoring adapter for mitsume-ggml.
// Mozc supplies complete surfaces. Both models share the same forward plan.
// A reverse pass, when requested, only compares the strongest four surfaces.

pub struct DirectRuntime {
    vocab: Vocab,
    lm: LmHolder,
    prefix_ids: Vec<i32>,
    rw: f32,
    rc: f32,
    pub name: String,
    pub backend: String,
}
impl DirectRuntime {
    pub fn open(dir: &Path, opts: RuntimeOptions) -> Result<Self, String> {
        let read = |n: &str| std::fs::read(dir.join(n)).map_err(|e| e.to_string());
        let config = read("config.json")?;
        let vocabulary = read("vocab.json")?;
        let cfg: ModelConfig = serde_json::from_slice(&config).map_err(|e| e.to_string())?;
        let chars: Vec<String> = serde_json::from_slice(&vocabulary).map_err(|e| e.to_string())?;
        let vocab = Vocab::from_chars(&chars);
        let st = SafetensorsFile::open(&dir.join("model.safetensors"))?;
        let has_q8 = st
            .entries
            .iter()
            .any(|(name, v)| name.starts_with("lm.") && v.dtype == 2);
        let packed = MOZKEY_MEDIUM.filter(|_| cfg.model == "mitsume-v1-medium");
        if has_q8 != packed.is_some() {
            return Err("incompatible direct model format".into());
        }
        if let Some((header, cfg_bytes, vocab_bytes, len)) = packed {
            if config != cfg_bytes
                || vocabulary != vocab_bytes
                || st.mmap.len() != len
                || st.mmap.get(8..st.data_offset) != Some(header)
            {
                return Err("unexpected direct Medium layout".into());
            }
        }
        let lm = cfg.lm.ok_or("no LM")?;
        let tt = ThreeTierConfig::default();
        let mut rw = opts.rw;
        let mut rc = opts.rc;
        // Vocab reserves five special token IDs.
        let size = (chars.len() + 5) as i32;
        let (lm, backend) = match (cfg.model.as_str(), lm.shared, lm.fwd, lm.rev) {
            ("mitsume-v1-nano", Some(s), None, None)
                if s.vocab_size == size && !s.shared_bidir.unwrap_or(false) =>
            {
                rw = rw.or(s.weight);
                rc = rc.or(s.rev_ctx_weight);
                let m = GgmlCharLM::from_bundle(
                    &s,
                    "lm.shared.",
                    &st,
                    size,
                    QuantMode::F16,
                    opts.device,
                    opts.n_threads,
                )?;
                let b = m.backend_name();
                (LmHolder::Shared(m, false), b)
            }
            ("mitsume-v1-medium", None, Some(f), Some(r))
                if f.vocab_size == size && r.vocab_size == size =>
            {
                let m = GgmlCharLM::from_bundle(
                    &f,
                    "lm.fwd.",
                    &st,
                    size,
                    QuantMode::Q8_0,
                    opts.device,
                    opts.n_threads,
                )?;
                let b = m.backend_name();
                let rev = GgmlCharLM::from_bundle(
                    &r,
                    "lm.rev.",
                    &st,
                    size,
                    QuantMode::Q8_0,
                    opts.device,
                    opts.n_threads,
                )?;
                (
                    LmHolder::Split {
                        fwd: m,
                        rev: Some(rev),
                    },
                    b,
                )
            }
            _ => return Err("unexpected model layout".into()),
        };
        Ok(Self {
            vocab,
            lm,
            prefix_ids: Vec::new(),
            rw: rw.unwrap_or(tt.rw),
            rc: rc.unwrap_or(tt.rc),
            name: cfg.model,
            backend,
        })
    }
    pub fn forward(&mut self, ctx: &str, texts: &[&str]) -> Result<(Vec<f32>, Vec<usize>), String> {
        if !(2..=16).contains(&texts.len()) {
            return Err("batch".into());
        }
        let plan = ExactForwardPlan::build(&self.vocab, ctx, self.lm.max_context(), texts);
        // Allow only an exact prefix hit, even on backends that can extend KV.
        // Exact reverse scoring builds a fresh batch and has no prefix state.
        if self.prefix_ids != plan.prefix_ids {
            match &mut self.lm {
                LmHolder::Shared(fwd, _) | LmHolder::Split { fwd, .. } => fwd.clear_cache(),
                LmHolder::None => unreachable!(),
            }
        }
        let f = self.lm.eval_exact_forward(&plan)?;
        self.prefix_ids = plan.prefix_ids;
        if f.len() != texts.len() || !f.iter().all(|v| v.is_finite()) {
            return Err("forward".into());
        }
        if !self.lm.has_reverse() {
            return Ok((f, Vec::new()));
        }
        let mut ids: Vec<_> = (0..texts.len()).collect();
        ids.sort_by(|a, b| f[*b].total_cmp(&f[*a]));
        if f[ids[0]] - f[ids[1]] >= ThreeTierConfig::default().rev_gate {
            ids.clear()
        } else {
            ids.truncate(4)
        }
        Ok((f, ids))
    }
    pub fn finish(
        &mut self,
        ctx: &str,
        texts: &[&str],
        f: &[f32],
        ids: &[usize],
    ) -> Result<Vec<f32>, String> {
        if f.len() != texts.len()
            || !(2..=4).contains(&ids.len())
            || ids.iter().any(|i| *i >= texts.len())
        {
            return Err("invalid shortlist".into());
        }
        let texts: Vec<_> = ids.iter().map(|i| texts[*i]).collect();
        let rp = ExactReversePlan::build(
            &self.vocab,
            ctx,
            self.lm.rev_max_context(),
            self.lm.rev_bos(),
            &texts,
        );
        let (r, c) = self.lm.eval_exact_reverse(&rp)?;
        if r.len() != ids.len() || c.len() != ids.len() {
            return Err("reverse".into());
        }
        let w = if ctx.is_empty() && self.rw > 0.0 {
            self.rw.max(0.55)
        } else {
            self.rw
        };
        // Keep the original ordering and exclude paths outside the shortlist.
        let mut scores = vec![-1.0e6; f.len()];
        for (j, &i) in ids.iter().enumerate() {
            scores[i] = f[i] + w * r[j] + self.rc * c[j]
        }
        if !scores.iter().all(|v| v.is_finite()) {
            return Err("scores".into());
        }
        Ok(scores)
    }
}
