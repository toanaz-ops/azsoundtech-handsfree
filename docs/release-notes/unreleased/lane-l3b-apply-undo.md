# Lane L3b — người bấm `ÁP DỤNG` đề xuất của AI, có sổ và nút hoàn tác

> **Mức ra thay đổi dự kiến (expected level change):** **0 dB khi không ai bấm gì.** Âm thanh đổi **chỉ khi một người bấm
> `ÁP DỤNG` hoặc `HOÀN TÁC` / `HOÀN TÁC HẾT AI`** trong bảng `COPILOT` (Geek mode), ở AUTO, lane M không đo, nấc AI
> ≥ `GỢI Ý`. LLM tự áp dụng (`TỰ LÁI`) vẫn bị khoá: `kLlmAiCeiling` giữ ở `Suggest` (lane L3c). Mỗi cú bấm = một đề xuất,
> tối đa một bậc, không hỏi lại vì hoàn tác được.
>
> Khi người bấm:
>
> - **Đào sâu:** sâu thêm **tối đa 6 dB (một bậc)** ở **đúng một tần số của notch detector đã đặt**, dốc 10 ms (giữ trạng
>   thái bộ lọc, không "cạch"), **không bao giờ sâu hơn trần hiện có, không bao giờ trên 0 dB**, không đổi Q.
> - **Giữ (hold):** **0 dB lúc áp dụng.** Notch chỉ không bắt đầu nhả trong 30–600 s (đồng hồ yên lặng đứng yên; phát hiện,
>   đào sâu, kẹp trần, chặn nhả khi có nguy cơ hú vẫn chạy như cũ).
> - **Nhả (release):** trả lại **tối đa độ sâu của notch đó**: bậc đầu **10 s sau cú bấm**, rồi **một bậc mỗi 10 s** (từ −12
>   xoá sau 20 s, từ −24 xoá sau 40 s); luôn đúng 10 s đầu không có gì đổi, kể cả khi cú bấm rơi ngay sau một bậc của thang thường. Bị **huỷ** nếu nguy cơ hú của slot chạm mức đóng băng (0,55 ×
>   `kConfirmScore` = 0,385, cả hai vế là tích 0..1) hoặc bin vang lại; bị từ chối nếu slot đang có nguy cơ hú, chưa có điểm,
>   notch đang `hold`, đã có một lần nhả AI đang chạy trên slot, lần nhả trước cách chưa tới 120 s, hoặc là lần nhả thứ 3 của
>   cùng một lượt gọi. Lần xoá cuối mang lý do `supervisor_release` và **không** ghi trí nhớ phòng.
>
> Chưa nghe thử trên PA thật; chưa có lượt gọi nhà cung cấp thật nào. Hoàn tác (đào sâu → về độ sâu cũ, hold → bỏ, nhả đang
> chạy → huỷ và đào lại **một bậc** mỗi lần bấm) chỉ giảm độ sâu hoặc bỏ cờ; hoàn tác đào sâu chỉ trả về một bậc **dưới 0 dB**.
> **Nhả đã xong không hoàn tác được.** Không đào sâu / giữ trên notch đang nhả, không giữ lần hai; muốn hoàn tác mục cũ khi
> đã có mục mới hơn trên cùng notch thì hoàn tác mục mới trước (nút mờ; `HOÀN TÁC HẾT AI` vẫn chạy). Không hoàn tác được khi
> lane M đang đo hoặc engine ở SOUNDCHECK (BYPASS thì được); bắt đầu đo huỷ lần nhả AI đang chạy.

## Phần 2 — bảng COPILOT

- Nút `ÁP DỤNG` sáng theo bộ kiểm của app (`AiSupervisor::applyVerdicts`, chỉ đọc); khi mờ có **một câu cố định** vì sao
  (18 lý do của `AiRefusal` + trạng thái controller, mỗi giá trị một câu, test đi qua mọi enumerator). Không bao giờ hiện
  chữ của AI.
- `ĐÃ ÁP DỤNG`: sổ (mới nhất trên, cuộn, tối đa 64 mục) với `HOÀN TÁC` từng mục và `HOÀN TÁC HẾT AI`; trạng thái `đang áp
  dụng` / `đã hoàn tác` / `đã bị thay` / `không hoàn tác được`. Hoàn tác khi bin đang rung vẫn được phép (D7) và hiện câu
  cảnh báo trên dòng trạng thái.
- Đề xuất và sổ **chung một vùng danh sách** (công tắc ở hàng tiêu đề) vì bảng chỉ cao 190 px ở 1440×920; dòng giải thích
  nhường chỗ khi có gì để thao tác. **Ở cửa sổ 1200×700 bảng COPILOT bị ẩn hẳn (như trước L3b).**
- Cột `BY`: `D>A` sau `ÁP DỤNG`, `D>H` sau `HOÀN TÁC`.
- Dòng giải thích của nấc `GỢI Ý` đổi: "Chỉ đề xuất: notch chỉ đổi khi bạn bấm ÁP DỤNG."
- Ảnh: `console-ai-apply.png`, `console-ai-ledger.png` (+ bản phóng `-zoom`), `console-ai-apply-min.png`.

## Gì đổi trong mã

- `NotchController`: `retuneNotch`, `holdNotch`, `requestRelease` (+ `undoRetune`, `cancelHold`, `cancelRelease`,
  `probeNotchByNid`, `isRingRiskRaised`); trường `aiHoldUntilLiveMs`, `supervisorRelease`, `revision`; `ClearReason::SupervisorRelease`,
  `RetuneReason::Undo`. Một dòng của bộ thang đọc `hold` (đồng hồ yên lặng), một nhánh nhả đọc cờ nhả, hai chỗ huỷ cờ (đóng băng
  nguy cơ hú, bin vang lại). Không thêm khoá, không cấp phát trên đường detector.
- `AiAction`: `validateApply` (mọi lý do từ chối ở spec 5.2) và `AiApplySource { HumanClick, Autonomous }`.
- `AiApplyLedger` (mới): áp dụng + sổ hoàn tác (`applied` / `undone` / `superseded` / `not_undoable`), `undo`, `undoAll`.
- `AiSupervisor`: `applyShownProposal`, `undoAiEntry`, `undoAllAi`, `aiLedger()`, `epoch()`, `applyVerdicts()` (chỉ đọc).
- `CopilotPanel`: `onApplyProposal` / `onUndoEntry` / `onUndoAll`, `setLedger`, `setNotice`, câu cố định (`refusalText`,
  `controllerStatusText`, `entryStateText`, `entrySentence`); `MainComponent` nối ba cú bấm (kiểm id còn trên sổ trước).
- Log (schema vẫn 4, chỉ thêm trường): `ai_decision` có thêm `decision` ∈ `applied` / `undone`, và `source`, `entry`, `from_db`,
  `to_db`, `hold_s`, `state`, `ringing`, `undo`; `notch_retune` có `reason: "undo"`; `notch_clear` có `reason: "supervisor_release"`.
  `tools/logstats.py`, `tools/copilot/copilot.py`, `tools/nn/dataset.py` đọc `reason` / `author` như chuỗi tự do: không đổi.

## Kiểm chứng

`AiAction.Refuses*` (một test mỗi lý do), `SupervisorApply.*` (gồm fuzz 10 000 lệnh), `SupervisorRelease.*`, `Hold.*`, `Undo.*`,
`AiMode.SuggestNeverAppliesOnItsOwnAndAnExplicitApplyDoes`; test trạng thái bộ lọc qua `NotchChain` (không `reset()`).
Phần 2: `AiApplyText.*` (mọi enumerator có câu), `AiApplyPanel.*` (nút theo id, đổi thứ tự), `AiApplyConsole.*` (nút thật →
bộ điều khiển thật: áp dụng đúng một lần, hoàn tác khôi phục độ sâu, `D>A` / `D>H`, chip D7, hoàn tác hết),
`AiApplyLayout.*` (không chồng lấn, không cắt chữ ở mọi cỡ bảng; đo bằng font thật).
