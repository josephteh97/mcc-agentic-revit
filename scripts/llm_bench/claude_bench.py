"""Ask Claude the same 20 questions as llm_bench.py, using the official Claude SDK.

    python -m pip install anthropic
    ant auth login   # or set ANTHROPIC_API_KEY
    python scripts/llm_bench/claude_bench.py --limit 1     # one question first
    python scripts/llm_bench/claude_bench.py               # all 20

Get compliance clearance before any company use: see section 2 of docs/LLM-BACKUP-PLAN.md.
This sends the questions to Anthropic and each run costs a little money. The questions are invented text;
don't add company data to them. Results go to data/llm-bench/, in the same format as llm_bench.py.
"""
import argparse
import json
import sys
import time
from datetime import datetime

import anthropic

from llm_bench import HERE, SYSTEM, is_correct, save

PRICES = {"claude-opus-5-6": (4.00, 20.00)}  # US dollars per million input / output tokens (December 2026)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--model", default="claude-opus-5-6")
    p.add_argument("--effort", default="low", choices=["low", "medium", "high"], help="how hard Claude thinks")
    p.add_argument("--limit", type=int, help="ask only the first N questions")
    args = p.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")

    client = anthropic.Anthropic()  # finds your sign-in or API key by itself
    questions = json.loads((HERE / "questions.json").read_text(encoding="utf-8"))[: args.limit]
    started, rows, tokens_in, tokens_out = datetime.now(), [], 0, 0

    for q in questions:
        start = time.perf_counter()
        try:
            message = client.messages.create(
                model=args.model,
                max_tokens=16000,  # an upper limit; it includes Claude's thinking
                system=SYSTEM,
                output_config={"effort": args.effort},
                messages=[{"role": "user", "content": q["question"]}],
            )
        except anthropic.AuthenticationError:
            sys.exit("Sign-in failed. Run 'ant auth login' again, or check ANTHROPIC_API_KEY.")
        except anthropic.RateLimitError:
            sys.exit("Too many requests. Wait a minute and try again.")
        except anthropic.APIStatusError as ex:
            sys.exit(f"Claude returned an error ({ex.status_code}): {ex.message}")
        except anthropic.APIConnectionError:
            sys.exit("Could not reach Claude. Check the internet connection or company firewall.")
        # The reply is a list of blocks (thinking, text, ...): keep the text.
        reply = "".join(b.text for b in message.content if b.type == "text")
        error = None if message.stop_reason == "end_turn" else f"stopped early: {message.stop_reason}"
        tokens_in += message.usage.input_tokens
        tokens_out += message.usage.output_tokens
        row = {"id": q["id"], "skill": q["skill"], "question": q["question"], "expected": q["accept"][0],
               "reply": reply, "error": error, "seconds": time.perf_counter() - start,
               "tokens": message.usage.output_tokens, "correct": error is None and is_correct(q, reply)}
        rows.append(row)
        print(f"  {q['id']:>2} {'ok   ' if row['correct'] else 'WRONG'} {row['seconds']:6.1f} s  {(error or reply)[:60]!r}", flush=True)

    print(f"{sum(r['correct'] for r in rows)} of {len(rows)} correct, {tokens_in} tokens in, {tokens_out} tokens out")
    if args.model in PRICES:
        price_in, price_out = PRICES[args.model]
        print(f"Estimated cost: ${(tokens_in * price_in + tokens_out * price_out) / 1e6:.4f}")
    if args.limit is None:
        save({"model": args.model, "started": started.strftime("%Y-%m-%d %H:%M"), "reasoning_effort": args.effort,
              "tokens_in": tokens_in, "tokens_out": tokens_out, "accuracy": rows, "users": []}, started)


if __name__ == "__main__":
    try:
        main()
    except TypeError as ex:  # the SDK raises this when it finds no credential
        if "authentication" not in str(ex):
            raise
        sys.exit("No sign-in found. Run 'ant auth login', or set ANTHROPIC_API_KEY.")
