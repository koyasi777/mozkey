// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

// Appended to the verified mitsume-ggml library in the private build tree.
// Use the exact batched plans and weights from the direct scoring trials.
impl GgmlRuntime {
    pub fn score_surfaces(&mut self, ctx: &str, texts: &[&str]) -> Result<Vec<f32>, String> {
        if !(2..=8).contains(&texts.len()) {
            return Err("invalid batch".into());
        }
        self.clear_cache();
        let rw = self.opts.rw.ok_or("rw")?;
        let rw = if ctx.is_empty() && rw > 0.0 {
            rw.max(0.55)
        } else {
            rw
        };
        let rc = self.opts.rc.ok_or("rc")?;
        let lm = &mut self.lm;
        let vocab = self.engine.vocab();
        let fp = ExactForwardPlan::build(vocab, ctx, lm.max_context(), texts);
        let fwd = lm.eval_exact_forward(&fp)?;
        let n = texts.len();
        let (rev, context) = if lm.has_reverse() && (rw != 0.0 || rc != 0.0) {
            let rp = ExactReversePlan::build(vocab, ctx, lm.rev_max_context(), lm.rev_bos(), texts);
            lm.eval_exact_reverse(&rp)?
        } else {
            (vec![0.0; n], vec![0.0; n])
        };
        if fwd.len() != n || rev.len() != n || context.len() != n {
            return Err("bad lengths".into());
        }
        let scores: Vec<f32> = (0..n)
            .map(|i| fwd[i] + rw * rev[i] + rc * context[i])
            .collect();
        if !scores.iter().all(|x| x.is_finite()) {
            return Err("bad scores".into());
        }
        Ok(scores)
    }
}
