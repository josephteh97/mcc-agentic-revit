# LLM test: qwen3.5:4b

Run: 2026-12-23 11:00

Reasoning effort: none

## Accuracy

**17 of 20 correct**, average 2.9 s per question.

| Skill | Correct |
|---|---|
| read | 5 of 5 |
| calculate | 6 of 8 |
| admit unknown | 2 of 2 |
| follow format | 2 of 3 |
| chinese | 2 of 2 |

### Wrong answers

| # | Question | Expected | Model said |
|---|---|---|---|
| 10 | Seven parallel grid lines are spaced 8000 mm apart. What is the distance from the first line to the last line in mm? | 48000 | 56000 |
| 11 | A slab is 10 m long, 5 m wide and 0.2 m thick. What is its volume in cubic metres? | 10 | 1 |
| 16 | Column C1 is 600 wide and 500 deep. Return only a JSON object with the keys type, width and depth. Use numbers for width and depth. | {'type': 'C1', 'width': 600, 'depth': 500} | {"type": "column", "width": 600, "depth": 500} |

## Users at the same time

Each user sends one request at the same moment; replies are capped at 40 tokens.

| Users at once | Average wait (s) | Slowest wait (s) | Total tokens/s | Failed |
|---|---|---|---|---|
| 1 | 5.1 | 5.1 | 5.9 | 0 |
| 2 | 6.8 | 9.1 | 6.6 | 0 |
| 4 | 12.3 | 19.7 | 6.1 | 0 |
| 8 | 24.9 | 42.2 | 5.6 | 0 |
