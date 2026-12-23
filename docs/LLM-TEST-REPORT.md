# Local LLM test report

Test date: 23 December 2026

## 1. Summary

Two open models were tested on the same office PC with the same 20 questions and the same multi-user test.

| | Llama 3.1 8B | Qwen 3.5 4B |
|---|---|---|
| Correct answers | 13 / 20 | **17 / 20** |
| Average time per question | 2.9 s | 2.9 s |
| Slowest wait, 1 user | 7.0 s | 5.1 s |
| Slowest wait, 8 users at once | 52.5 s | 42.2 s |
| Failed requests | 0 | 0 |
| Download size | 4.6 GB | 3.1 GB |

- **Model choice:** of these two, Qwen 3.5 4B is the better choice for this PC. It answered more questions correctly and is smaller.
- **Users:** this PC suits one or two people at a time. Extra requests wait in a queue, whichever model is used.
- **Calculations:** neither model is reliable. Let the model read the values and let ordinary code calculate.
- **Next step:** run the same test on a GPU server, with permission, to measure how many users it can serve.

**中文摘要:** 在同一台办公电脑上,用相同的20道题测试了两个开源模型。Qwen 3.5 4B答对17题,Llama 3.1 8B答对13题。
两个模型同时处理多个请求时都需要排队,这台电脑适合1至2人同时使用。两个模型的计算结果都不可靠,计算应由程序完成。
建议获得许可后,在GPU服务器上运行同一套测试。

## 2. What was tested

| Item | Detail |
|---|---|
| PC | AMD Ryzen 5 5500U (6 cores), 15.3 GB RAM, no dedicated graphics card |
| Model server | Ollama 0.40.25 with its default settings; both models ran on the processor only |
| Accuracy test | 20 short questions with known answers, marked by a script; every raw reply is saved |
| Multi-user test | 1, 2, 4 and 8 requests sent at the same moment, replies capped at 40 tokens |
| Settings | Temperature 0. Models were told to give only the final answer. Qwen's hidden reasoning was off |

The questions use invented text. No company drawings or data were used, and everything ran on the PC.

## 3. Accuracy

| Skill | Llama 3.1 8B | Qwen 3.5 4B |
|---|---|---|
| Reading short notes | 5 / 5 | 5 / 5 |
| Calculating | 3 / 8 | 6 / 8 |
| Admitting something isn't stated | 2 / 2 | 2 / 2 |
| Following a format | 2 / 3 | 2 / 3 |
| Chinese | 1 / 2 | 2 / 2 |
| **Total** | **13 / 20** | **17 / 20** |

Every wrong answer:

| # | Question (shortened) | Correct | Llama said | Qwen said |
|---|---|---|---|---|
| 6 | Height from L2 (4200 mm) to L3 (7800 mm) | 3600 | 4200 | correct |
| 7 | 12 + 8 + 5 beams in total | 25 | 17 | correct |
| 9 | Columns on a 4 × 5 grid | 20 | 16 | correct |
| 10 | Length across 7 grid lines, 8000 mm apart | 48000 | 56000 | 56000 |
| 11 | Volume of a 10 × 5 × 0.2 m slab, in m³ | 10 | 50 | 1 |
| 16 | JSON for column C1, 600 wide, 500 deep | type "C1" | type "rectangle" | type "column" |
| 19 | Number of B2 beams in a Chinese note | 9 | 12 | correct |

Question 16 is debatable, because "type" can mean the column's name or its kind. Accepting both answers would give
14 and 18, with the same ranking.

The wrong calculations look as confident as the right ones, so a user could not spot them from the reply alone.

## 4. Users at the same time

| Users at once | Llama: average / slowest wait | Llama: total tokens/s | Qwen: average / slowest wait | Qwen: total tokens/s |
|---|---|---|---|---|
| 1 | 7.0 s / 7.0 s | 5.0 | 5.1 s / 5.1 s | 5.9 |
| 2 | 10.3 s / 13.6 s | 5.1 | 6.8 s / 9.1 s | 6.6 |
| 4 | 16.6 s / 26.2 s | 5.3 | 12.3 s / 19.7 s | 6.1 |
| 8 | 28.9 s / 52.5 s | 5.3 | 24.9 s / 42.2 s | 5.6 |

Total speed hardly changes as users are added, and replies finish one after another. The PC was working through a
queue, so each extra person adds to the wait. Changing the model did not remove this limit.

Part of Qwen's shorter wait comes from shorter replies: about 30 tokens, against 35 for Llama.

"Users at once" means requests at the same moment, not the number of people with access. People who only ask now and
then can share the PC, but they will wait when their requests overlap.

## 5. Related result: reading a real drawing

Earlier this month, a much larger model (Qwen-SEA-LION 27B) was tested in this project on one structural drawing, also
on an office PC. It created 64 model elements, including 14 columns, but took about 17 hours and made some errors, such
as beams running diagonally across bays. A 4B model placed no columns on the same drawing. Details are in
[PROGRESS.md](PROGRESS.md).

This was a different test, so its results can't be compared directly with the scores above. It does show that a good
score on short text does not mean a model can read drawings.

## 6. Recommendations

1. **Use a small local model for:** finding facts in short text, for one or two people at a time, with someone checking
   the answers.
2. **Don't rely on it for:** calculations, or building a model from drawings without checking.
3. **For more users:** test a GPU server running vLLM, which is designed to process many requests together. This has not
   been measured here.
4. **When a new model is released:** run the same 20 questions, so that models are compared on equal terms.

## 7. Limits of this test

- Each model was run once, with only 20 questions. A gap of four questions is a good sign, not proof.
- The questions were short text, not drawings or long documents.
- Asking for the answer without working probably lowered the calculation scores.
- Turning on Qwen's hidden reasoning might improve its answers, but would make it slower. This was not tested.
- Other programs on the PC may have affected the timings.

## 8. Run the test again

```powershell
python scripts/llm_bench/llm_bench.py --model llama3.1:8b
python scripts/llm_bench/llm_bench.py --model qwen3.5:4b --reasoning-effort none
```

For another server with an OpenAI-compatible address, change the address and model name. Get permission before testing
several users on a shared server, or keep `--users 1`:

```powershell
python scripts/llm_bench/llm_bench.py --base-url http://HOST:8000/v1 --model NAME --users 1
```

Files: [test script](../scripts/llm_bench/llm_bench.py) · [questions](../scripts/llm_bench/questions.json) ·
[Llama results](../data/llm-bench/llama3.1-8b-20261223-093608.md) ·
[Qwen results](../data/llm-bench/qwen3.5-4b-20261223-110025.md)
