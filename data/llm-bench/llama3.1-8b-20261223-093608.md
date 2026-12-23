# LLM test: llama3.1:8b

Run: 2026-12-23 09:36

## Accuracy

**13 of 20 correct**, average 2.9 s per question.

| Skill | Correct |
|---|---|
| read | 5 of 5 |
| calculate | 3 of 8 |
| admit unknown | 2 of 2 |
| follow format | 2 of 3 |
| chinese | 1 of 2 |

### Wrong answers

| # | Question | Expected | Model said |
|---|---|---|---|
| 6 | Levels: L1 at 0 mm, L2 at 4200 mm, L3 at 7800 mm. What is the height from L2 to L3 in mm? | 3600 | 4200 mm |
| 7 | Schedule: B1 has 12 pieces, B2 has 8 pieces, B3 has 5 pieces. How many beams are there in total? | 25 | 17 |
| 9 | A grid has lines A, B, C, D in one direction and lines 1, 2, 3, 4, 5 in the other. There is one column at every intersection. How many columns are there? | 20 | 16 |
| 10 | Seven parallel grid lines are spaced 8000 mm apart. What is the distance from the first line to the last line in mm? | 48000 | 56000 |
| 11 | A slab is 10 m long, 5 m wide and 0.2 m thick. What is its volume in cubic metres? | 10 | 50 |
| 16 | Column C1 is 600 wide and 500 deep. Return only a JSON object with the keys type, width and depth. Use numbers for width and depth. | {'type': 'C1', 'width': 600, 'depth': 500} | { "type": "rectangle", "width": 600, "depth": 500 } |
| 19 | 梁B1的截面为300x600,共12根。梁B2的截面为300x750,共9根。B2有多少根?只回答数字。 | 9 | 12 |

## Users at the same time

Each user sends one request at the same moment; replies are capped at 40 tokens.

| Users at once | Average wait (s) | Slowest wait (s) | Total tokens/s | Failed |
|---|---|---|---|---|
| 1 | 7.0 | 7.0 | 5.0 | 0 |
| 2 | 10.3 | 13.6 | 5.1 | 0 |
| 4 | 16.6 | 26.2 | 5.3 | 0 |
| 8 | 28.9 | 52.5 | 5.3 | 0 |
