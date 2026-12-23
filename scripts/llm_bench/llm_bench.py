"""Test any model behind an OpenAI-compatible address (Ollama, vLLM, a company server).

Part 1, accuracy: 20 fixed questions with known answers (questions.json).
Part 2, users: sends 1, 2, 4 and 8 requests at the same moment and times them.

    python scripts/llm_bench/llm_bench.py --model llama3.1:8b
    python scripts/llm_bench/llm_bench.py --base-url http://HOST:8000/v1 --model NAME --users 1

Part 2 puts load on the server: on a shared server, get permission first or use --users 1.
A server that needs a key reads it from the LLM_API_KEY environment variable.
Results go to data/llm-bench/ as a .md report and a .json file with every raw reply.
Standard library only.
"""
import argparse
import json
import os
import re
import statistics
import sys
import threading
import time
import urllib.error
import urllib.request
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parents[1] / "data" / "llm-bench"
SYSTEM = "Give only the final answer. No explanation and no working."


def chat(args, messages, max_tokens):
    """One request. Returns the reply, seconds taken, tokens written and any error."""
    body = {"model": args.model, "messages": messages, "max_tokens": max_tokens, "temperature": 0, "stream": False}
    if args.reasoning_effort:
        body["reasoning_effort"] = args.reasoning_effort
    headers = {"Content-Type": "application/json"}
    if os.environ.get("LLM_API_KEY"):
        headers["Authorization"] = "Bearer " + os.environ["LLM_API_KEY"]
    req = urllib.request.Request(args.base_url.rstrip("/") + "/chat/completions", json.dumps(body).encode(), headers)
    start = time.perf_counter()
    try:
        with urllib.request.urlopen(req, timeout=args.timeout) as res:
            data = json.load(res)
        reply, error = data["choices"][0]["message"].get("content") or "", None
        tokens = (data.get("usage") or {}).get("completion_tokens", 0)
    except urllib.error.HTTPError as ex:
        reply, tokens, error = "", 0, f"HTTP {ex.code}: {ex.read()[:200].decode(errors='replace')}"
    except (OSError, ValueError, KeyError, IndexError) as ex:
        reply, tokens, error = "", 0, f"{type(ex).__name__}: {ex}"
    return {"reply": reply, "seconds": time.perf_counter() - start, "tokens": tokens, "error": error}


def is_correct(question, reply):
    kind, accept = question["check"], question["accept"]
    if kind == "number":  # the last number in the reply, ignoring "1,000" commas and m2/m3 units
        text = re.sub(r"(?<=\d),(?=\d{3})", "", reply)
        text = re.sub(r"\bm\^?[23]\b", "", text)
        numbers = re.findall(r"-?\d+(?:\.\d+)?", text)
        return bool(numbers) and float(numbers[-1]) in [float(a) for a in accept]
    if kind == "json":
        match = re.search(r"\{.*\}", reply, re.S)
        try:
            return bool(match) and json.loads(match.group()) in accept
        except ValueError:
            return False
    text = reply.lower().replace("×", "x").strip().strip(".*`\"' ")
    text = re.sub(r"\s*([x,])\s*", r"\1", text)
    text = re.sub(r"\s*mm$", "", text)
    return text in accept


def run_accuracy(args):
    questions = json.loads((HERE / "questions.json").read_text(encoding="utf-8"))
    rows = []
    for q in questions:
        r = chat(args, [{"role": "system", "content": SYSTEM}, {"role": "user", "content": q["question"]}], 60)
        r.update(id=q["id"], skill=q["skill"], question=q["question"], expected=q["accept"][0],
                 correct=r["error"] is None and is_correct(q, r["reply"]))
        rows.append(r)
        print(f"  {q['id']:>2} {'ok   ' if r['correct'] else 'WRONG'} {r['seconds']:6.1f} s  {(r['error'] or r['reply'])[:60]!r}", flush=True)
    return rows


def run_users(args, users):
    """Every simulated user sends one request at the same moment."""
    results, barrier = [None] * users, threading.Barrier(users + 1)

    def one(i):
        # The text starts differently for each user, so the server can't reuse an earlier prompt.
        prompt = f"Request {users}-{i + 1}. In about 30 words, explain what a computer server does."
        barrier.wait()
        results[i] = chat(args, [{"role": "user", "content": prompt}], args.load_tokens)

    threads = [threading.Thread(target=one, args=(i,)) for i in range(users)]
    for t in threads:
        t.start()
    barrier.wait()
    start = time.perf_counter()
    for t in threads:
        t.join()
    wall = time.perf_counter() - start
    good = [r for r in results if not r["error"]]
    seconds = [r["seconds"] for r in good]
    row = {"users": users, "failed": users - len(good), "wall_seconds": wall,
           "average_seconds": statistics.mean(seconds) if seconds else None,
           "slowest_seconds": max(seconds) if seconds else None,
           "tokens_per_second": sum(r["tokens"] for r in good) / wall, "requests": results}
    if seconds:
        print(f"  {users} at once: average {row['average_seconds']:.1f} s, slowest {row['slowest_seconds']:.1f} s, "
              f"{row['tokens_per_second']:.1f} tokens/s in total, {row['failed']} failed", flush=True)
    else:
        print(f"  {users} at once: all failed: {results[0]['error']}", flush=True)
    return row


def report(result):
    out = [f"# LLM test: {result['model']}", "", f"Run: {result['started']}", ""]
    if result["reasoning_effort"]:
        out += [f"Reasoning effort: {result['reasoning_effort']}", ""]
    if result["accuracy"]:
        rows = result["accuracy"]
        out += ["## Accuracy", "", f"**{sum(r['correct'] for r in rows)} of {len(rows)} correct**, "
                f"average {statistics.mean(r['seconds'] for r in rows):.1f} s per question.", "",
                "| Skill | Correct |", "|---|---|"]
        for skill in dict.fromkeys(r["skill"] for r in rows):
            group = [r for r in rows if r["skill"] == skill]
            out.append(f"| {skill} | {sum(r['correct'] for r in group)} of {len(group)} |")
        wrong = [r for r in rows if not r["correct"]]
        if wrong:
            out += ["", "### Wrong answers", "", "| # | Question | Expected | Model said |", "|---|---|---|---|"]
            for r in wrong:
                said = " ".join((r["error"] or r["reply"]).split()).replace("|", "\\|")[:150]
                out.append(f"| {r['id']} | {r['question']} | {r['expected']} | {said} |")
        out.append("")
    if result["users"]:
        out += ["## Users at the same time", "",
                f"Each user sends one request at the same moment; replies are capped at {result['load_tokens']} tokens.", "",
                "| Users at once | Average wait (s) | Slowest wait (s) | Total tokens/s | Failed |", "|---|---|---|---|---|"]
        for r in result["users"]:
            avg, slow = (f"{r[k]:.1f}" if r[k] is not None else "-" for k in ("average_seconds", "slowest_seconds"))
            out.append(f"| {r['users']} | {avg} | {slow} | {r['tokens_per_second']:.1f} | {r['failed']} |")
        out.append("")
    return "\n".join(out)


def save(result, started, folder=OUT):
    folder.mkdir(parents=True, exist_ok=True)
    base = folder / f"{re.sub(r'[^A-Za-z0-9.-]+', '-', result['model'])}-{started:%Y%m%d-%H%M%S}"
    Path(f"{base}.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    Path(f"{base}.md").write_text(report(result), encoding="utf-8")
    print(f"Saved {base}.md")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--base-url", default="http://127.0.0.1:11434/v1")
    p.add_argument("--model", required=True)
    p.add_argument("--users", type=int, nargs="*", default=[1, 2, 4, 8], help="requests to send at once (default: 1 2 4 8)")
    p.add_argument("--skip-accuracy", action="store_true")
    p.add_argument("--load-tokens", type=int, default=40, help="reply length cap in the users test")
    p.add_argument("--reasoning-effort", help='for thinking models such as Qwen 3.5: "none" turns hidden reasoning off in Ollama')
    p.add_argument("--timeout", type=int, default=300)
    p.add_argument("--out", type=Path, default=OUT)
    args = p.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")

    started = datetime.now()
    print("Loading the model (not timed)...", flush=True)
    warm = chat(args, [{"role": "user", "content": "Say hi."}], 5)
    if warm["error"]:
        sys.exit(f"The model did not answer: {warm['error']}")
    result = {"model": args.model, "started": started.strftime("%Y-%m-%d %H:%M"), "load_seconds": warm["seconds"],
              "load_tokens": args.load_tokens, "reasoning_effort": args.reasoning_effort, "accuracy": [], "users": []}
    if not args.skip_accuracy:
        print("Accuracy:", flush=True)
        result["accuracy"] = run_accuracy(args)
    if args.users:
        print("Users at the same time:", flush=True)
        result["users"] = [run_users(args, n) for n in args.users]

    save(result, started, args.out)


if __name__ == "__main__":
    main()
