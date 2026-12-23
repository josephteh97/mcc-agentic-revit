# AI backup plan: keeping AI available when hosted models are down

Draft 1, 23 December 2026. For review on Monday, 28 December 2026.

Labels: **[Checked]** from the source listed in section 12 · **[Measured]** tested on our PC · **[Calculated]** from
published model data · **[Proposed]** our suggestion, to be confirmed.

## 1. Summary

**Goal:** staff can keep using AI if hosted services such as Claude or ChatGPT stop working because of war, sanctions,
a network cut, an account block or an ordinary outage.

**Recommendation:**

1. **Main backup:** run Qwen-SEA-LION v4.5 27B with vLLM on a GPU server the company controls.
2. **Second location:** keep a ready-to-start copy on the company's own cloud or another approved server.
3. **Last resort:** keep a small model on selected PCs, which works with no network at all.
4. **Before any crisis:** store every file needed to rebuild the system offline, in two places, and practise the switch.

**Two matters need a compliance decision first (section 2).** They affect whether hosted models may be used at all,
and which GPUs the company may buy or rent.

**中文摘要:** 本方案的目标是在Claude、ChatGPT等外部服务因战争、制裁、断网或账号停用而无法使用时,保证公司仍有可用的AI。
建议以公司可控GPU服务器上的Qwen-SEA-LION 27B(vLLM部署)为主要备用,以公司云为第二地点,以普通电脑上的小模型作为最后保障。
所有模型文件和安装包应提前离线保存两份,并定期演练。使用外部模型和采购GPU之前,须先由法务与合规部门确认。

## 2. Decisions needed from legal and compliance

This section reports public rules and is not legal advice.

### 2.1 Hosted models may already be unavailable to the company

- Anthropic does not allow Claude to be used by entities that are majority-owned or controlled, directly or indirectly,
  by companies in unsupported regions, wherever they operate. Its policy covers the apps, the API, and Claude through
  cloud platforms and resellers. Mainland China and Hong Kong are not on its supported list; Singapore is. **[Checked]**
- OpenAI's API list includes Singapore, but not mainland China or Hong Kong. Access from outside the listed places can
  lead to an account being blocked. **[Checked]** We have not checked OpenAI's ownership rules.

**If the company is majority-owned by a mainland China parent, Claude should not be the company's main service or part
of this plan without clearance.** An account block would then be a present risk, not only a wartime one.

### 2.2 GPU purchase and rental may need a licence

Law-firm summaries of US export rules say that: **[Checked, secondary sources]**

- advanced AI chips supplied to entities headquartered in China need a licence, even when the entity is in another
  country such as Singapore;
- a November 2026 rule added licence requirements for advanced GPUs sent to Singapore and some other countries, and
  also addresses remote use of overseas data centres.

We have not confirmed how these rules treat each GPU model named in this report.

**Ask compliance:** which GPUs may the company buy, which may it rent, and does its existing cloud already offer
approved capacity? Suppliers should be told the company's ownership. **An approved server that the company already has
is the best starting point.** If it uses non-NVIDIA chips, vLLM support for that chip and model must be tested.

## 3. What could go wrong

| Event | Hosted AI | Overseas cloud GPU | Company GPU server | Small model on a PC |
|---|---|---|---|---|
| Provider outage | Down | Works | Works | Works |
| Account blocked or sanctions | Down | **May also be cut off** | Works | Works |
| International internet cut | Down | Down | Works | Works |
| Office network failure | Down | Down | Down for users | Works |
| Server room loses power | Works | Works | Down without backup power | Laptops work until the battery runs out |
| GPU breaks | Works | Works | Down until replaced | Works |

**A rented server overseas is not enough for a war scenario,** because it can fail for the same reasons as Claude or
ChatGPT. The company needs at least one copy on equipment it controls.

## 4. The backup levels

| Level | What runs | When it is used | Target time to switch [Proposed] |
|---|---|---|---|
| 0 | Hosted model, only if cleared under 2.1 | Normal work | - |
| 1 | SEA-LION 27B on the company GPU server | Hosted model down or not allowed | 5 minutes |
| 2 | Same model on the company cloud or second site | Level 1 server down | 1 hour |
| 3 | Qwen 3.5 4B on selected PCs | No network or no server | 15 minutes |

If hosted models are not cleared, Level 1 becomes the everyday service and Level 2 its backup.

**How staff connect:** every application calls one internal address (a gateway such as LiteLLM) and one model name,
`company-llm`. IT changes what is behind that name, so applications don't need to change.

## 5. Which model

| Model | Licence | Weights | Reads images | Assessment |
|---|---|---|---|---|
| **Qwen-SEA-LION v4.5 27B** | MIT | 55.6 GB | Yes | **First choice.** Fits one 96 GB GPU; tuned for English and Southeast Asian languages |
| Qwen3.6 27B FP8 | Apache 2.0 | 30.9 GB | Yes | **Second choice.** The base of SEA-LION, in an official smaller format; fits one 48 GB GPU |
| GLM-4.6V-Flash | MIT | 20.6 GB | Yes | Independent alternative from another developer |
| GLM-5.3-Flash | MIT | 328 GB | Yes | Too large to start with: at least four 96 GB GPUs for the weights alone |
| GLM-5.3 | Custom | 756 GB | No | Not practical: at least nine 96 GB GPUs; licence needs review |

Licences and sizes are **[Checked]** on each Hugging Face page; GPU counts are **[Calculated]**.

- SEA-LION's page says the model **has not been aligned for safety**. Use it internally, with people checking answers.
- SEA-LION and Qwen3.6 share the same base, so they may share the same weaknesses. GLM-4.6V-Flash gives variety.
- None of these larger models has been tested with our 20 questions yet. The final choice should follow that test.
- These models should not be assumed to match Claude or ChatGPT. The aim is to keep essential work going.

## 6. GPU sizing

Each request using the full 32,768-token context needs about 2 GiB of GPU memory, on top of the model. **[Calculated]**

| GPU setup | SEA-LION 27B, full precision (BF16) | Qwen3.6 27B, FP8 |
|---|---|---|
| One 48 GB GPU | Does not fit | About 3 full-length requests |
| **One 96 GB GPU** | **About 15 full-length requests** | About 26 full-length requests |
| Two 48 GB GPUs | About 10 full-length requests | About 22 full-length requests |

The calculation lets vLLM use 92% of GPU memory and reserves 5 GiB per GPU for everything else. Most requests are
shorter than the full context, so more will usually fit. **These figures show what fits in memory, not how fast it
runs.** Speed must be measured on the actual server.

**Recommended starting size:** one 96 GB GPU, or an approved equivalent, plus a second one as a spare or at Level 2.

## 7. Parameters

### 7.1 Model server

| Parameter | Starting value | Reason |
|---|---|---|
| vLLM version | 0.17.0 or later, then fixed | Minimum listed for Qwen3.6 27B, the base model **[Checked]** |
| Precision | BF16 | Uses the original SEA-LION files without conversion |
| `--max-model-len` | 32768 | Matches this project's current setting; the model supports up to 262144 **[Checked]** |
| `--max-num-seqs` | 12 | Below the calculated limit of 15 |
| `--gpu-memory-utilization` | 0.92 | Leaves some memory free |
| `--tensor-parallel-size` | 1 | Number of GPUs sharing the model |
| Hidden reasoning | Off by default | Faster; turn on for difficult work after testing |
| Tool calling | On, parser `qwen3_coder` | Needed by this project's agent; listed for the base model, test with SEA-LION |
| Temperature | 0 to 0.2 | More consistent answers |
| Maximum reply | 2048 tokens | Stops one request holding the server for too long |
| Request timeout | 120 seconds | Longer for batch jobs |

Example start command on the Linux server **(not yet run)**:

```bash
export HF_HUB_OFFLINE=1
export VLLM_API_KEY="<from the company password store>"
vllm serve /models/Qwen-SEA-LION-v4.5-27B-IT \
  --served-model-name company-llm \
  --host 127.0.0.1 --port 8000 \
  --max-model-len 32768 \
  --max-num-seqs 12 \
  --gpu-memory-utilization 0.92 \
  --tensor-parallel-size 1 \
  --enable-auto-tool-choice --tool-call-parser qwen3_coder \
  --reasoning-parser qwen3 \
  --default-chat-template-kwargs '{"enable_thinking": false}'
```

`127.0.0.1` means only the gateway on the same server can reach the model. The gateway handles user sign-in and HTTPS.

### 7.2 When to switch [Proposed]

| Parameter | Starting value |
|---|---|
| Health check | One short test question every 30 seconds |
| Switch when | 3 checks fail in a row, or more than 20% of requests fail within 5 minutes |
| Switch back when | The main service has worked for 30 minutes and IT approves |
| Who may switch by hand | One named person and one deputy |
| Known account block, sanction or conflict | Switch by hand immediately; don't wait for failures |

**Privacy rule:** the gateway must never send a request from an internal model to an outside service automatically.

### 7.3 Users

The number of users is not yet known. To estimate requests at the same moment:

> people using AI in the busy hour × share of time each is waiting for an answer

Example: 100 people × 5% = 5 requests on average. Plan for about twice that, so 10. Collect the real number before
buying anything.

## 8. The offline kit

Prepare this now, because downloads may not be possible in a crisis:

- [ ] SEA-LION 27B files (55.6 GB), Qwen3.6 27B FP8 (30.9 GB) and Qwen 3.5 4B (3.1 GB)
- [ ] vLLM container image and gateway installer, with fixed versions
- [ ] GPU driver and operating system installers
- [ ] Licence texts and model pages
- [ ] Checksums, to prove that the files are complete and unchanged
- [ ] The start command, settings, test questions and a printed step-by-step guide

Keep **two copies in two locations**, at least one of them disconnected from the network. Allow 500 GB for each copy.
Rebuild from the kit once, with the internet unplugged, to prove that it works.

## 9. Switching steps

1. Confirm the failure: is it one user, the office network, or the provider?
2. The named person switches `company-llm` to the next working level.
3. Ask three known test questions and check the answers.
4. Tell staff which level is in use, what is slower, and what not to use it for.
5. Record the time, reason and any problems.
6. Return to normal only after 30 minutes of stable service.

**In backup mode:** put safety, tender and site-critical work first. Don't rely on the model for calculations or
engineering decisions; a qualified person must check them.

## 10. Proof so far, and tests still needed

**Already measured** on an office PC without a GPU ([full report](LLM-TEST-REPORT.md)):

| | Llama 3.1 8B | Qwen 3.5 4B |
|---|---|---|
| Correct out of 20 | 13 | **17** |
| Slowest wait, 1 user | 7.0 s | 5.1 s |
| Slowest wait, 8 users at once | 52.5 s | 42.2 s |

This supports Level 3: a small model works on an ordinary PC for one or two people at a time. The runs used a local
model server, but the PC was online; a run with the network disconnected is still needed.

**Pass marks before Level 1 goes live [Proposed]:**

| Test | Pass mark |
|---|---|
| The same 20 questions | At least 18 correct |
| 30 real, approved work questions, marked by staff | At least 24 acceptable |
| 8 requests at once | Slowest wait under 15 seconds, none failed |
| Continuous running | 24 hours without a crash |
| Internet unplugged | The server restarts and answers |
| Switching practice | Done within 5 minutes by someone following the guide |

Practise switching every 3 months. Review the model every 6 months using the same tests.

## 11. Cost and schedule

### Cost guide

| Item | Guide price |
|---|---|
| Rent one 96 GB GPU (RTX PRO 6000) | US$1.56 to 5.50 an hour, or about US$1,140 to 4,015 a month if always on |
| Buy one 96 GB GPU card | About US$16,000, without the server |
| Model licences | No fee for the recommended models |
| Server, storage, backup power, staff time | Quotes needed |

Prices come from public web pages, are not Singapore quotes, and assume that compliance allows the purchase or rental.

### Proposed schedule

| When | Work | Result |
|---|---|---|
| Mon 28 Dec | Review this draft | Decisions in section 13 |
| Week 1 | Compliance answers; count users; request server access | Approved hardware route |
| Week 2 | Install the model; run the tests | Measured accuracy and speed |
| Week 3 | Set up the gateway; build the offline kit | Working Levels 1 and 3 |
| Week 4 | Unplugged test, switching practice, handover | Go-live decision |

The dates depend on getting an approved server in Week 1.

## 12. Sources

- [Anthropic supported regions policy](https://www.anthropic.com/supported-countries) and
  [September 2025 ownership announcement](https://www.anthropic.com/news/updating-restrictions-of-sales-to-unsupported-regions)
- [OpenAI API supported countries](https://help.openai.com/en/articles/5347006-openai-api-supported-countries-and-territories)
- US export rules:
  [Legal 500 on the November 2026 rule](https://www.legal500.com/intelligence/united-states/technology/ai-diffusion-20-bis-introduces-new-export-controls-on-advanced-gpus-and-overseas-data-centers),
  [Liang + Mooney on China-linked entities](https://customscourt.com/bis-clarifies-advanced-computing-export-controls-china-linked-entities-remain-subject-to-licensing-requirements/)
- Models: [Qwen-SEA-LION v4.5 27B](https://huggingface.co/aisingapore/Qwen-SEA-LION-v4.5-27B-IT) ·
  [Qwen3.6 27B FP8](https://huggingface.co/Qwen/Qwen3.6-27B-FP8) ·
  [GLM-4.6V-Flash](https://huggingface.co/zai-org/GLM-4.6V-Flash) ·
  [GLM-5.3-Flash](https://huggingface.co/zai-org/GLM-5.3-Flash) · [GLM-5.3](https://huggingface.co/zai-org/GLM-5.3)
- vLLM: [server settings](https://docs.vllm.ai/en/stable/configuration/engine_args/) ·
  [Qwen3.6 27B recipe](https://recipes.vllm.ai/Qwen/Qwen3.6-27B)
- [RTX PRO 6000 prices](https://www.thundercompute.com/blog/nvidia-rtx-pro-6000-pricing)

## 13. Decisions requested on Monday

1. Who in legal or compliance will answer section 2, and by when?
2. Which approved server or company cloud can be used for the test, and what chips does it have?
3. How many people need AI during a crisis, and for which tasks?
4. Which data may the backup model process?
5. Who is responsible for switching, and who is the deputy?
