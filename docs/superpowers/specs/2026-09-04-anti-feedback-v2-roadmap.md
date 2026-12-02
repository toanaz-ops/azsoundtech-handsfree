# Roadmap: Anti-feedback v2 — bảy lane, xếp theo phụ thuộc dữ liệu

**Ngày:** 2026-09-04. **Owner quyết:** "làm tất cả" (hội thoại 2026-09-05).
**Nghiên cứu nền:** [`../../research/2026-09-04-anti-feedback-next-gen.md`](../../research/2026-09-04-anti-feedback-next-gen.md).
**Trạng thái:** roadmap đã duyệt hướng; mỗi lane có spec riêng khi đến lượt.

## Nguyên tắc xếp thứ tự

Thứ tự đi theo **cái gì nuôi cái gì**, không theo độ hấp dẫn thương mại:

- Lane nào sinh dữ liệu hoặc phép đo mà lane sau cần thì đi trước.
- Lane không đụng audio path đi trước lane đụng audio path, để mỗi
  release alpha chỉ mang một thay đổi DSP.
- Mỗi lane = một spec + một plan + một worktree + một release alpha.
  Không gộp hai lane vào một release.

## Bảng lane

| # | Lane | Đụng audio path? | Cần gì trước | Spec |
|---|---|---|---|---|
| S | **Stereo-aware detection**: một detector/slot nhìn cả hai làn, notch đặt theo làn, nút LINK | Có (tap làn 1, lệnh mang lane mask) | không | [`2026-09-05-stereo-aware-detection-design.md`](2026-09-05-stereo-aware-detection-design.md) |
| D | **Vòng dữ liệu**: nút oan/đúng trên notch list, log session JSONL (magnitudes quanh sự kiện, không lưu audio) | Không | không | [`2026-09-05-data-loop-design.md`](2026-09-05-data-loop-design.md) |
| G | **Gain-aware notch**: depth theo nhu cầu (đo thực nghiệm, không từ τ), nhả dần thay vì nhả cụt, nối data ring-risk | Có (depth thay đổi theo thời gian) | S (lane), D (đo hiệu quả) | [`2026-09-06-gain-aware-notch-design.md`](2026-09-06-gain-aware-notch-design.md) — **đã hạ cánh 1.2.0** |
| M | **đã merge main `d64133d`** (owner "merge, chạy tiếp cho tới khi xong" 17/09/2026, PR #4), **đã đóng gói 1.3.0 alpha** (gate 714/714, SHA-256 `C844186E…`, `Z:\My Drive\RELEASE\ALPHA TEST`, chưa ai nghe trên rig) — nhánh `feat/lane-m-active-soundcheck`, 43 commit, 12 task SDD, final review 0 finding mở; 15 mục Q chốt tạm (Q24) chờ nghe rig để lật lại | 2026-09-17 |
| C | **Classifier nhỏ** trên detector thread (RTNeural), phân loại hú vs nốt nhạc, feature L/R từ S | Không (chỉ quyết định, không xử lý) | D (nhãn), S (feature) | viết khi D có ≥ vài trăm nhãn từ alpha |
| L | **LLM copilot**: đọc telemetry qua tool call, gợi ý cho soundman | Không | D (telemetry) | [`2026-10-20-llm-copilot-design.md`](2026-10-20-llm-copilot-design.md) — L1 offline |
| A | **AFC**: NLMS + PEM, watchdog + fallback notch — fallback notch = thang G (đặt −6, đào 6 dB/300 ms, nhả 30 s + 10 s/bậc) | Có, nặng nhất | M (đo loa→mic), G (fallback) | viết cuối cùng |
| U | **Hai chế độ giao diện**: Dumb mode (≤ 3 nút) ⇄ Geek mode (console đầy đủ hiện tại) — quyết định owner 06/09/2026 | Không | G (G định nghĩa 3 nút là gì) | brainstorm trước; xem [`../../research/2026-09-06-cedar-realtime-plugins.md`](../../research/2026-09-06-cedar-realtime-plugins.md) §6 |

Tùy chọn không xếp lane riêng, gắn vào lane gần nhất khi có nhu cầu:
frequency shift 3–5 Hz cho mode Speech (gắn G), delay modulation (gắn A).

## Đồ thị phụ thuộc

```mermaid
flowchart LR
    S[S · Stereo-aware] --> G[G · Gain-aware notch]
    D[D · Data loop] --> G
    S --> M[M · Soundcheck đo]
    D --> C[C · Classifier]
    S --> C
    D --> L[L · LLM copilot]
    M --> A[A · AFC]
    G --> A
```

S và D **song song** được: S đụng `AudioEngine`/`NotchController`/DSP, D
đụng GUI notch list + một logger mới. Điểm chồng duy nhất là
`NotchListPanel` (S thêm cột lane, D thêm nút verdict) và
`MainComponent` ctor. Merge S trước, D rebase.

## Mỗi lane phải đạt

1. Spec trong `docs/superpowers/specs/`, tự review, owner duyệt.
2. Plan từ spec, sub-agent thực hiện từng task, verifier độc lập đọc
   file thật (không đọc báo cáo của agent làm).
3. Build + `ctest` dán output. Lane đụng audio path: nêu **mức thay đổi
   level dự kiến** ngay trong spec.
4. GUI thay đổi: ảnh render từ `HandsFreeSnapshot`, đọc lại ảnh.
5. `docs/GIOI-THIEU.md` + `docs/KY-THUAT-CHONG-HU.md` cập nhật cùng
   commit khi hành vi user-visible đổi.
6. `pwsh -File installer\release-alpha.ps1` đưa build cho tester, note
   gửi tester nêu rõ lane vừa đổi gì.
7. PR lên `origin/main`, CI xanh (dán `gh pr checks`), merge qua PR — không
   merge local vào main. Xem `docs/GIT-WORKFLOW.md`.

## Trạng thái

| Lane | Trạng thái | Ngày |
|---|---|---|
| S | **đã làm xong** trên nhánh `claude_desk/feedback-detection-upgrade-102019` (24 commit, suite 397/397, review toàn nhánh sạch); đã merge main (lane P, 1.0.5) vào nhánh 2026-09-05, `savePreset` ghi notch theo làn + `linked`; release 1.1.1 alpha (1.1.0 là bản nhánh chưa gộp, bỏ); **đã merge main** (trước lane R, main `d58eac0`→`6b8d084` 06/09/2026); 1.1.3 alpha mang S+D+R | 2026-09-05 |
| D | **đã làm xong** trên nhánh `feat/data-loop` (8 task + fix wave sau verifier độc lập & review toàn nhánh, suite 432/432); **release 1.1.2 alpha đã đẩy** lên `Z:\My Drive\RELEASE\ALPHA TEST` (gate 432/432, SHA-256 `51E28F8EDD6E…`); **đã merge main** `e9da9c6` (owner, 05/09/2026 chiều) | 2026-09-05 |
| G | **đã merge main `68dd7ef`** (owner "merge master local" 07/09/2026), **đã đóng gói 1.2.0 alpha** (gate 547/547, SHA-256 `F701FFFC…`, `Z:\My Drive\RELEASE\ALPHA TEST`, chưa ai nghe trên rig) — nhánh `claude_desk/lane-g-brainstorm-sdd-f3c568`, 40 commit, 10 task SDD + fix rounds, final review 0 finding mở: thang độ sâu theo nhu cầu (đặt −6/−12, đào 6 dB mỗi 300 ms, trần = slider), nhả dần 30 s + 10 s/bậc, đóng băng nhả khi RING RISK ≥ RISING (slot-global, không trần thời gian), nhớ phòng 5 phút, ramp độ sâu 10 ms trong `Biquad`, `notch_retune` trong log session, `preset_load` đọc/ghi trần (Q11, `ceiling_applied`) | 2026-09-07 |
| M | **đã merge main `d64133d`** (owner "merge, chạy tiếp cho tới khi xong" 17/09/2026, PR #4), **đã đóng gói 1.3.0 alpha** (gate 714/714, SHA-256 `C844186E…`, `Z:\My Drive\RELEASE\ALPHA TEST`, chưa ai nghe trên rig) — nhánh `feat/lane-m-active-soundcheck`, 43 commit, 12 task SDD, final review 0 finding mở; 15 mục Q chốt tạm (Q24) chờ nghe rig để lật lại | 2026-09-17 |
| C | **C0 đã merge main `2d189d6`** (PR #38, 09/11/2026): log bóng `candidate_features` cho ứng viên suýt đạt, chưa có suy luận, không đổi âm thanh — [`2026-11-09-candidate-feature-log-design.md`](2026-11-09-candidate-feature-log-design.md). **Đã đóng gói 1.5.0 alpha** (09/11/2026). **C1a + C1b đã merge main `2840811` / `3991ee5`** (PR #49, #50, 09/11/2026, owner bảo làm ngay ở Q16): RTNeural `ModelT` + backend STL ghim theo SHA, mạng 16-16-8-1 chạy **bóng** trên luồng detector với model **chưa huấn luyện** `untrained-fixture-v1`, ghi `nn_score` vào log (`log_schema: 3`); không đổi quyết định notch, mức ra đổi 0 dB — [`2026-11-09-candidate-classifier-design.md`](2026-11-09-candidate-classifier-design.md). **Chưa đóng gói** (chờ Q22: file ghi công bên thứ ba). **C1c (09/11/2026): đường huấn luyện offline dưới `tools/nn/`** — dựng dữ liệu từ log (chỉ notch có verdict), huấn luyện numpy, đánh giá chia theo session, cổng đóng-theo-mặc-định (dữ liệu thật ≥ 300 verdict từ ≥ 3 session, AUC ≥ 0,80 và hơn `score` ≥ 0,05, …) và test `ctest` chặn mọi model chưa qua cổng bị nhúng vào app. Chạy thử trọn vẹn trên một tập **tổng hợp** (576 dòng, AUC 0,972 — không nói gì về phòng thật); cổng từ chối nó vì không phải dữ liệu thật, app vẫn chạy `untrained-fixture-v1`. CI bấm tay trên `main` `90818cc`: Windows, macOS clang, GCC ASan/UBSan, TSan đều xanh. Còn lại: **chưa có một nhãn thật nào** — cần log + verdict từ tester rồi chạy lại đường ống (issue #48); soát mã nguồn RTNeural: [`../../research/2026-11-09-rtneural-realtime-audit.md`](../../research/2026-11-09-rtneural-realtime-audit.md) | 2026-11-09 **10/11/2026:** Fable review lane C1 ra 6 mục Medium, sửa ở PR #53 (cổng đòi ≥ 6 session, ≥ 30 dòng giữ lại mỗi nhãn, cận dưới khoảng tin cậy AUC ≥ baseline); C1a–C1c **đã đóng gói 1.5.1** (model chưa huấn luyện, chạy bóng, 0 dB). Kế tiếp C2 = mạng nơ-ron TỰ LÁI (chỉ độ sâu khởi điểm), **khoá tới khi có model thật qua cổng assist** — [`2026-11-09-ai-drive-design.md`](2026-11-09-ai-drive-design.md). **02/12/2026: C2 K1 đã merge `main` `7d7a04e` (PR #61) và đóng gói 1.7.0 alpha** (gate đạt, 1129 test đăng ký; CI Windows + clang + GCC ASan/UBSan + TSan xanh; model nhúng vẫn `shadow` nên 0 dB): file trọng số mang `authority` + `assist_threshold`, `NotchController::setNetworkActs` + bước 2b trong `placeConfirmed` (sâu thêm tối đa 6 dB ở tần số detector đã chọn, ≥ 300 ms đầu, trong trần, không đụng Soundcheck), cổng `gate.py --for assist` (D5: ≥ 60 dòng giữ lại, ≥ 95 % hú thật) + `export_assist.py` là đường duy nhất ghi `assist`, ctest `nn_embedded_model_gate` đánh rớt model assist thiếu báo cáo khớp sha; model nhúng vẫn `untrained-fixture-v1` quyền `shadow` nên **0 dB ở mọi ngõ ra**; K2 (xác nhận sớm) **không làm**; nấc `TỰ LÁI` vẫn khoá tới L3c. **Việc chặn:** chưa một nhãn thật nào — cần ≥ 300 verdict từ ≥ 6 session (TESTER-NOTES xin tester bấm GOOD/FALSE và gửi log). Sổ: D15. |
| L | **L1 xong (offline)** 2026-10-20: `tools/copilot/copilot.py` — 7 luật phát hiện từ log session (không mạng) + `--ask` hỏi Claude qua 4 tool chỉ đọc; app không đổi; Q1–Q5 điều phối chốt tạm (God mode 21/10). Bước sau: chỉnh ngưỡng trên log alpha thật; GUI chỉ khi owner quyết khoá API/mạng. **L2a + L2b đã merge main `66aa063` / `8f048a7`** (PR #37, #40, 09/11/2026): tiến trình phụ `HandsFreeCopilot.exe`, bảng COPILOT ở Geek mode (luật cố định, không mạng), ô hỏi AI với khoá của người dùng (Claude qua SDK hoặc dịch vụ tương thích OpenAI, khoá cất bằng DPAPI, bộ lọc an toàn nghiêng về chặn) — [`2026-11-09-copilot-panel-design.md`](2026-11-09-copilot-panel-design.md). **Đã đóng gói 1.5.0 alpha** (09/11/2026, gate 951/951); **chưa một lượt gọi nhà cung cấp thật nào** (owner chọn thử bằng khoá Anthropic của mình, Q16); không đổi đường âm thanh | 2026-11-09 **10/11/2026:** Fable review phase AI ra 2 High + 3 Medium, sửa ở PR #55 và **đã đóng gói 1.5.1**: dòng cảnh báo cố định dưới mọi câu trả lời, khoá gắn với origin, không dùng khoá từ biến môi trường, `http://` không qua proxy, tắt đồng ý luôn lưu. Bộ lọc câu trả lời đo độc lập vẫn lọt 29/145 lời khuyên nguy hiểm tự nhiên (1.5.0: 27/32), chặn nhầm 7/74 — dừng vá danh sách từ (Q31). Kế tiếp L3 = AI tự lái notch (TẮT / BÓNG / GỢI Ý / TỰ LÁI, đánh dấu tác giả trên biểu đồ), pha L3a 0 dB — [`2026-11-09-ai-drive-design.md`](2026-11-09-ai-drive-design.md). **12/11/2026: L3a đã merge `main` `758fd80` (PR #58) và đóng gói 1.6.0 alpha** (gate đạt, 1102 test đăng ký): công tắc TẮT / BÓNG / GỢI Ý / TỰ LÁI (khoá), cột BY, dấu `+A`, log schema 4, đề xuất chỉ xem được C++ kiểm lại mỗi tick, ngân sách gọi 2 phút / 12 giờ / 40 lần mở / 90 s; Fable review + 2 lượt kiểm chứng, D14. Mọi kiểm thử dùng máy chủ giả — chưa lượt gọi thật. Kế tiếp L3b (người ÁP DỤNG + hoàn tác), L3c (LLM tự lái), C2 (mạng tự lái). **02/12/2026: L3b đã viết (phần 1 đường áp dụng + sổ hoàn tác, phần 2 nút `ÁP DỤNG` / `HOÀN TÁC` / `HOÀN TÁC HẾT AI` trong bảng COPILOT), đã merge `main` `17041db` (PR #63) và đóng gói 1.8.0 alpha** (02/12/2026, gate đạt, 1207 test đăng ký): người bấm thì mới đổi notch — đào sâu ≤ 6 dB một bậc, hold 0 dB, nhả một bậc mỗi 10 s; `TỰ LÁI` vẫn khoá tới L3c; chưa một lượt gọi nhà cung cấp thật nào, chưa nghe thử trên PA. Sổ: D16, D17. **L3c (02/12/2026): TỰ LÁI cho LLM, đã merge `main` `c70b9b1` (PR #66) và đóng gói 1.9.0 alpha** (gate đạt, 1255 test đăng ký; CI Windows + clang + GCC ASan/UBSan + TSan xanh; Fable review cả pha AI C2 + L3b + L3c: 0 High / 4 Medium, đã sửa — D21) - `kLlmAiCeiling = Act`; mỗi đề xuất qua `validateApply(..., Autonomous)` rồi cùng cửa `applyShownProposal`; giới hạn cứng trong C++ (mỗi lượt <=2 đào / <=2 giữ / <=2 nhả, <=1 hành động mỗi notch; <=6 hành động tự động / 10 phút toàn app; <=1 đào / notch / 5 phút; người hoàn tác một mục AI khoá chỗ đó 10 phút; giới hạn theo chỗ = slot + bin ±1, không phân biệt L/R); cầu dao khoá tới khi mở app lại (3 lượt hỏng liên tiếp; 3 lần người hoàn tác mục AI trong 10 phút, ở mọi chế độ); hạ về GỢI Ý nhưng bật lại được (rời AUTO / lane M đo, mất hoặc đổi cấu hình AI, khởi động lại thiết bị / nạp preset / CLEAR ALL); chưa một lượt gọi nhà cung cấp thật nào, chưa nghe thử trên PA. Sổ: D19, D20, D21 (chốt tạm, chờ chủ). **1.9.1 alpha (02/12/2026, `main` `bd48600`, gate đạt, 1258 test đăng ký):** thêm PR #67 — dọn log cũ không còn xoá file có verdict (0 dB). |
| A | **DỪNG 2026-10-19** (owner: "không chấp nhận bất kỳ méo mó tiêu cực nào"): spec rev 2 + mô phỏng cho thấy PEM-AFC chỉ PEM không chứng minh được "không méo" trên tín hiệu có màu (+2 dB MSG, bộ lọc gần như không học ở bước an toàn); dịch tần cho +6 dB nhưng đổi tiếng → loại. Nghiên cứu giữ ở `tools/afc/` + `docs/superpowers/decisions/2026-10-19-lane-a-afc.md`. Mở lại khi có khử tương quan không đổi tiếng + bộ đo "không méo" trên ghi âm rig | 2026-10-19 |
| U | **đã merge main** qua PR #7 (owner "merge, chạy tiếp cho tới khi xong" 18/10/2026, Q13 chấp nhận tạm Q5–Q12): Dumb/Geek, wizard 3 bước, `settings.json` qua thư viện `az_host_settings`, peak meter đầu vào; CI Windows 775/775; spec 1 vòng + code 4 vòng phản biện, 0 finding mở ngoài minor ghi trong PR; **đã đóng gói 1.4.0 alpha** (09/11/2026, gate 833/833) | 2026-10-18 |
| F | **P1 (2026-10-20)**: ước lượng tần số dưới-bin (nội suy parabol log-biên độ, sai số ≤ 0,016 bin), notch đặt đúng tần số hú; ở 315 Hz độ cắt tại tần số hú −4,5 → −18 dB. Từ khảo sát `docs/research/2026-10-20-defeedback-landscape.md`; P2 (notch hẹp, Q thích nghi) đi sau, P3 (PHPR + độ đều tốc độ tăng) chờ nhạc thu và nhãn D, P4 (soundcheck pha + coherence) chờ rig và quyết định giấy phép `rta-tool` | 2026-10-20 |

**Quyết định điều phối viên (Task 3, lane D, 2026-09-05):** amendment A-9 của
plan lane D — "reset Detector của lane 1 khi một slot widen 1→2" — bị **rút
khỏi lane D khi review**. Reset chỉ Detector mà không đụng lịch sử của
`CandidateScorer` để lại history cũ, khiến hai trục rise/novelty bị bão hòa về
0 trong ~200 ms trên làn vừa quay lại — **dễ dãi hơn** hành vi 1.1.1 đang
chạy, không phải chặt hơn. Việc có nên chặn `riseReferenceMs` cho làn tái nhập
sau khi widen hay không là **quyết định owner còn treo cho lane S**. Chi tiết:
`.superpowers/sdd/2026-09-05-data-loop/progress.md`, mục "Task 3: CONTROLLER
RULING".
