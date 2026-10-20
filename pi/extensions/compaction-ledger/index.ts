/**
 * Evidence-ledger compaction for the GoldenEye 007 PC port (pi/ package).
 * Targets the installed pi 1.3.0 extension API: the session_before_compact
 * hook (SessionBeforeCompactResult) plus ctx.modelRegistry for request-time
 * auth resolution. The first-party examples/ in the npm package target a
 * different API generation — re-check dist/core/extensions/types.d.ts and
 * dist/core/model-registry.d.ts before copying anything from them.
 *
 * Auth note: the summarization call goes through
 * ctx.modelRegistry.complete(), which resolves the provider's stored
 * credential (models.json apiKey) at request time. The legacy
 * completeSimple from "@earendil-works/pi-ai/compat" must NOT be used:
 * it only reads options.apiKey or process.env, and pi does not export
 * models.json keys into the process env, so it fails with
 * "No API key for provider: <name>" for every configured provider.
 *
 * What it does:
 *
 *  1. Overrides the compaction summary with an evidence-ledger prompt: every
 *     live hypothesis about the bug being worked gets one line tagged
 *     refuted / unvalidated / validated(<artifact>). "Diagnosed" is
 *     forbidden without a maintainer A/B or a passing golden sweep.
 *     Motivated by pi session 01a11ec6 (the #150 cull hunt): the 04:52Z
 *     compaction promoted an unvalidated hypothesis to "diagnosed" and the
 *     post-compaction turns built the next three fix candidates on that
 *     false premise.
 *
 *  2. Summarizer model selection: GE_COMPACT_MODEL (fully-qualified
 *     "provider/model", e.g. "strata/strata-coder-hard" or
 *     "openrouter/deepseek/deepseek-v4-pro") overrides the package default
 *     DEFAULT_COMPACT_MODEL; GE_COMPACT_MODEL="session" forces the session
 *     model. When neither is set, the default (a $0-cap OpenRouter free
 *     model, see DEFAULT_COMPACT_MODEL) is used if resolvable in the local
 *     model registry. Remote failures (unregistered model, no stored auth,
 *     provider error, rate limit, network, 120 s wall cap) automatically
 *     retry the SAME ledger compaction on the session model -- i.e. the
 *     local host serving this session, with the smaller digest cap --
 *     before giving up. Warnings name the failed model AND the provider's
 *     error message (completeSimple-era "empty summary" hid it).
 *     Failure mode is safe by design: only if every attempt fails does the
 *     handler return nothing and pi's built-in compaction proceed unchanged.
 *
 * GE_COMPACT_LEDGER=0 disables the extension's override entirely.
 */
import type { Model } from "@earendil-works/pi-ai";
import type {
  ExtensionAPI,
  ExtensionContext,
  SessionBeforeCompactEvent,
  SessionBeforeCompactResult,
} from "@earendil-works/pi-coding-agent";

const EVIDENCE_LEDGER_PROMPT = [
  "The summary MUST start with a section titled `Evidence ledger`. For every",
  "live hypothesis or open claim about the bug/work item being pursued, write",
  "exactly one line in this form:",
  "  - <claim> -- refuted | unvalidated | validated (<artifact>)",
  "where <artifact> is a concrete check: a named log file, a golden-sweep",
  "frame, a maintainer A/B, or a commit. Rules:",
  '  - A fix that has not passed a maintainer A/B or a golden sweep is',
  '"unvalidated", never "diagnosed" or "root-caused".',
  "  - Carry forward the previous summary's ledger lines that are still live;",
  "    do not drop a refutation just because it was summarized before.",
  "After the ledger, include: the uncommitted-tree state (files, which work",
  "item each belongs to), the next concrete step, and -- if the session's",
  "brief had a BUDGET line -- the remaining budget.",
].join("\n");

// Package-level default summarizer (reviewable, per-machine override via
// GE_COMPACT_MODEL). Deliberately a $0-cost free model: one call per
// compaction. Requires the machine's pi config to have a working OpenRouter
// key (the key never lives in this repo); without one, the safe fallback
// chain below takes over.
const DEFAULT_COMPACT_MODEL = "openrouter/minimax/minimax-m3.1-flash:free";

const SUMMARY_SYSTEM = [
  "You are writing the context-compaction summary for a coding-agent session.",
  "Produce a compact, dense handoff summary that a fresh session can resume",
  "work from. Preserve: the active task, refuted hypotheses (so they are not",
  "retried), the uncommitted tree state, standing environment rules, and the",
  "next concrete step. No filler, no restating this instruction.",
].join("\n");

// ---------------------------------------------------------------- transcript

type Msg = { role?: string; content?: unknown; toolName?: string; [k: string]: unknown };

function contentText(content: unknown): string {
  if (typeof content === "string") return content;
  if (Array.isArray(content)) {
    return content
      .map((p) => {
        if (p && typeof p === "object") {
          const o = p as Record<string, unknown>;
          if (o.type === "text") return (o.text as string) ?? "";
          if (o.type === "toolCall" || o.type === "tool_use")
            return `[tool call: ${(o.name as string) ?? "?"}]`;
          if (o.type === "image" || o.type === "image_url") return "[image]";
        }
        return "";
      })
      .join(" ");
  }
  return "";
}

function truncate(s: string, n: number): string {
  return s.length <= n ? s : s.slice(0, n) + ` [${s.length - n} chars elided]`;
}

function digestMessages(messages: Msg[], capChars: number): string {
  // D957 R20d: keep the NEWEST messages that fit and elide the oldest (the
  // previous version kept the oldest and dropped the most recent work).
  const lines: string[] = [];
  let budget = capChars;
  for (let i = messages.length - 1; i >= 0; i--) {
    const m = messages[i];
    const role = m?.role ?? "unknown";
    let text = contentText(m?.content).replace(/\s+/g, " ").trim();
    if (role === "toolResult" || m?.toolName) text = truncate(text, 400);
    const line = `[${role}] ${text}`.trim();
    if (budget - line.length - 1 < 0 && lines.length > 0) {
      lines.push(`[... ${i + 1} earlier messages elided ...]`);
      break;
    }
    budget -= line.length + 1;
    lines.push(line);
  }
  return lines.reverse().join("\n");
}

// Transcript digest cap (chars). Small on the session-model path so it
// stays fast and within a local window; a strong remote model has room to
// see the whole summarized span, which is where its value is.
const DIGEST_CAP_SESSION = 24000;
const DIGEST_CAP_STRONG = 80000;

// Wall cap for a non-session (remote) summarization attempt. A hung
// network must not hang the compaction; the session-model retry runs
// locally and uses the caller's signal without this extra cap.
const REMOTE_ATTEMPT_TIMEOUT_MS = 120000;

function buildLedgerPrompt(
  prep: SessionBeforeCompactEvent["preparation"],
  extraInstructions: string | undefined,
  digestCap: number,
): string {
  const sections: string[] = [];
  if (prep.previousSummary) {
    sections.push(
      "## Previous compaction summary (update it; carry forward still-live ledger lines)\n" +
        prep.previousSummary,
    );
  }
  sections.push(
    `## Transcript to summarize (${prep.messagesToSummarize.length} messages)\n` +
      digestMessages(prep.messagesToSummarize as Msg[], digestCap),
  );
  if (prep.turnPrefixMessages?.length) {
    sections.push(
      `## Split-turn prefix (${prep.turnPrefixMessages.length} messages)\n` +
        digestMessages(prep.turnPrefixMessages as Msg[], 8000),
    );
  }
  if (extraInstructions) {
    sections.push(`## Extra custom instructions\n${extraInstructions}`);
  }
  sections.push(EVIDENCE_LEDGER_PROMPT);
  return sections.join("\n\n");
}

// ------------------------------------------------------------------- models

function pickSummarizer(ctx: ExtensionContext): Model<any> | undefined {
  const env = process.env.GE_COMPACT_MODEL?.trim();
  if (env === "session") return ctx.model; // explicit: ledger prompt, session model
  const spec = env || DEFAULT_COMPACT_MODEL;
  if (spec) {
    const i = spec.indexOf("/");
    if (i > 0 && i < spec.length - 1) {
      const m = ctx.modelRegistry.find(spec.slice(0, i), spec.slice(i + 1));
      if (m) return m;
      try {
        ctx.ui.notify?.(`compaction-ledger: model "${spec}"${env ? "" : " (default)"} not found; using session model`, "warning");
      } catch {
        /* headless */
      }
    }
  }
  return ctx.model;
}

function extractSummaryText(resp: unknown): string {
  const r = resp as { content?: unknown };
  if (Array.isArray(r?.content)) {
    return (r.content as Array<Record<string, unknown>>)
      .filter((p) => p?.type === "text")
      .map((p) => (p.text as string) ?? "")
      .join("");
  }
  return typeof r?.content === "string" ? (r.content as string) : "";
}

async function summarizeWith(
  ctx: ExtensionContext,
  model: Model<any>,
  prompt: string,
  signal: AbortSignal | undefined,
): Promise<string> {
  const maxTokens = Math.min(
    8192,
    Math.max(2048, Math.floor(((model as { maxTokens?: number }).maxTokens ?? 4096) / 2)),
  );
  // ctx.modelRegistry.complete() resolves request-time auth from the model's
  // stored credentials (models.json). The legacy completeSimple from
  // "@earendil-works/pi-ai/compat" does NOT: it reads only options.apiKey or
  // process.env (OPENROUTER_API_KEY / <PROVIDER>_API_KEY), and pi does not
  // export models.json keys into the process env -- so every attempt died
  // with "No API key for provider: X", surfacing as a useless "empty summary".
  const resp = await ctx.modelRegistry.complete(
    model as never,
    {
      systemPrompt: SUMMARY_SYSTEM,
      messages: [{ role: "user", content: prompt }],
    },
    { signal, maxTokens, temperature: 0.2 },
  );
  // completeSimple resolves (does not throw) on provider errors: stopReason
  // "error" + errorMessage, empty content. Without this, every provider-side
  // failure (429, 400, 404, network) surfaces as the useless "empty summary".
  const r = resp as { stopReason?: string; errorMessage?: string } | undefined;
  if (r?.stopReason === "error" && r.errorMessage) {
    throw new Error(`summarizer provider error: ${r.errorMessage.slice(0, 400)}`);
  }
  const summary = extractSummaryText(resp);
  if (!summary.trim()) {
    const detail = r?.errorMessage
      ? `: ${r.errorMessage.slice(0, 400)}`
      : r?.stopReason
        ? ` (stopReason=${r.stopReason})`
        : "";
    throw new Error(`summarizer returned an empty summary${detail}`);
  }
  return summary;
}

// -------------------------------------------------------------------- entry

export default function (pi: ExtensionAPI): void {
  pi.registerCommand("compact-ledger", {
    description: "Compact now with the evidence-ledger summary prompt (usage: /compact-ledger [extra instruction])",
    handler: async (args: string, ctx: ExtensionContext) => {
      // buildLedgerPrompt appends EVIDENCE_LEDGER_PROMPT itself (D957 R20d: it was sent twice)
      const instructions = args ? `Additional user instruction: ${args}` : "";
      ctx.compact({
        customInstructions: instructions,
        onError: (err) => {
          try {
            ctx.ui.notify?.(`compaction failed: ${err.message}`, "error");
          } catch {
            /* headless */
          }
        },
      });
      try {
        ctx.ui.notify?.("Compaction started (evidence ledger)", "info");
      } catch {
        /* headless */
      }
    },
  });

  pi.on("session_before_compact", async (event, ctx): Promise<SessionBeforeCompactResult | undefined> => {
    if (process.env.GE_COMPACT_LEDGER === "0") return; // opt-out: built-in compaction
    const prep = event.preparation;
    const primary = pickSummarizer(ctx);
    if (!primary) return; // no model resolvable -> built-in compaction
    // Attempt chain: the chosen (usually remote) model first; if it is not
    // the session model, the session model -- i.e. the local host actually
    // serving this session -- is the automatic fallback: same ledger
    // prompt, smaller digest, no extra wall cap. Both fail -> built-in.
    const attempts: Array<{ model: Model<any>; isSession: boolean }> = [
      { model: primary, isSession: primary === ctx.model },
    ];
    if (!attempts[0].isSession && ctx.model) attempts.push({ model: ctx.model, isSession: true });
    for (let i = 0; i < attempts.length; i++) {
      const a = attempts[i];
      // Pre-check stored credentials so a missing key says so explicitly
      // instead of failing mid-call.
      try {
        if (typeof ctx.modelRegistry.hasConfiguredAuth === "function" && !ctx.modelRegistry.hasConfiguredAuth(a.model)) {
          if (a.isSession) {
            ctx.ui.notify?.(`compaction-ledger: no configured auth for ${a.model.provider}/${a.model.id}; using built-in compaction`, "warning");
            return;
          }
          ctx.ui.notify?.(`compaction-ledger: no configured auth for ${a.model.provider}/${a.model.id}; retrying on session model`, "warning");
          continue;
        }
      } catch {
        /* pre-check unavailable -- proceed to the real attempt */
      }
      let signal = event.signal;
      try {
        if (!a.isSession && typeof AbortSignal !== "undefined" && typeof AbortSignal.any === "function") {
          signal = AbortSignal.any([event.signal, AbortSignal.timeout(REMOTE_ATTEMPT_TIMEOUT_MS)]);
        }
        const prompt = buildLedgerPrompt(
          prep,
          event.customInstructions,
          a.isSession ? DIGEST_CAP_SESSION : DIGEST_CAP_STRONG,
        );
        const summary = await summarizeWith(ctx, a.model, prompt, signal);
        try {
          const which = i === 0
            ? "Compaction complete (evidence ledger)"
            : "Compaction complete (evidence ledger, session-model fallback after remote failure)";
          ctx.ui.notify?.(`${which}: ${prep.tokensBefore} -> ~${Math.ceil(summary.length / 4)} tokens`, "info");
        } catch {
          /* headless */
        }
        return {
          compaction: {
            summary,
            firstKeptEntryId: prep.firstKeptEntryId,
            tokensBefore: prep.tokensBefore,
          },
        };
      } catch (err) {
        const msg = (err as Error).message ?? String(err);
        if (a.isSession) {
          try {
            ctx.ui.notify?.(`compaction-ledger: all summarizers failed (${msg}); using built-in compaction`, "warning");
          } catch {
            /* headless */
          }
          return; // undefined -> pi's built-in compaction takes over
        }
        try {
          ctx.ui.notify?.(`compaction-ledger: ${a.model.provider}/${a.model.id} failed (${msg}); retrying on session model`, "warning");
        } catch {
          /* headless */
        }
      }
    }
  });
}
