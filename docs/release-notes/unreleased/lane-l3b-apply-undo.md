# Lane L3b (phần 1/2) — đường áp dụng và sổ hoàn tác cho đề xuất của AI; CHƯA có nút bấm

> **Mức ra thay đổi dự kiến (expected level change):** bản đóng gói ở phần 1: **0 dB ở mọi ngõ ra.** Đường áp dụng
> chỉ chạy khi `AiSupervisor::applyShownProposal` được gọi, và phần 1 không có nút nào gọi nó (nút `ÁP DỤNG` là phần 2).
> LLM tự áp dụng (`TỰ LÁI`) vẫn bị khoá: `kLlmAiCeiling` giữ ở `Suggest`.
>
> Khi phần 2 nối nút (chỉ khi **người bấm**, ở AUTO, lane M không đo, chế độ AI ≥ `GỢI Ý`):
>
> - **Đào sâu:** sâu thêm **tối đa 6 dB (một bậc)** ở **đúng một tần số của notch detector đã đặt**, dốc 10 ms (giữ trạng
>   thái bộ lọc, không "cạch"), **không bao giờ sâu hơn trần hiện có, không bao giờ trên 0 dB**, không đổi Q.
> - **Giữ (hold):** **0 dB lúc áp dụng.** Notch chỉ không bắt đầu nhả trong 30–600 s (đồng hồ yên lặng đứng yên; phát hiện,
>   đào sâu, kẹp trần, chặn nhả khi có nguy cơ hú vẫn chạy như cũ).
> - **Nhả (release):** trả lại **tối đa độ sâu của notch đó**, **một bậc mỗi 10 s**, bắt đầu một nhịp sau cú bấm, tổng ≥ 30 s
>   từ −24 dB; notch đã ở −6 chờ thêm 10 s rồi mới xoá. Bị **huỷ** nếu nguy cơ hú của slot chạm mức đóng băng (0,55 ×
>   `kConfirmScore` = 0,385, cả hai vế là tích 0..1) hoặc bin vang lại; bị từ chối nếu slot đang có nguy cơ hú, chưa có điểm,
>   notch đang `hold`, đã có một lần nhả AI đang chạy trên slot, lần nhả trước cách chưa tới 120 s, hoặc là lần nhả thứ 3 của
>   cùng một lượt gọi. Lần xoá cuối mang lý do `supervisor_release` và **không** ghi trí nhớ phòng.
>
> Chưa nghe thử trên PA thật; chưa có lượt gọi nhà cung cấp thật nào. Hoàn tác (đào sâu → về độ sâu cũ, hold → bỏ, nhả đang
> chạy → huỷ và về độ sâu lúc bấm) chỉ giảm độ sâu hoặc bỏ cờ. **Nhả đã xong không hoàn tác được.**

## Gì đổi trong mã

- `NotchController`: `retuneNotch`, `holdNotch`, `requestRelease` (+ `undoRetune`, `cancelHold`, `cancelRelease`,
  `probeNotchByNid`, `isRingRiskRaised`); trường `aiHoldUntilLiveMs`, `supervisorRelease`, `revision`; `ClearReason::SupervisorRelease`,
  `RetuneReason::Undo`. Một dòng của bộ thang đọc `hold` (đồng hồ yên lặng), một nhánh nhả đọc cờ nhả, hai chỗ huỷ cờ (đóng băng
  nguy cơ hú, bin vang lại). Không thêm khoá, không cấp phát trên đường detector.
- `AiAction`: `validateApply` (mọi lý do từ chối ở spec 5.2) và `AiApplySource { HumanClick, Autonomous }`.
- `AiApplyLedger` (mới): áp dụng + sổ hoàn tác (`applied` / `undone` / `superseded` / `not_undoable`), `undo`, `undoAll`.
- `AiSupervisor`: `applyShownProposal`, `undoAiEntry`, `undoAllAi`, `aiLedger()`, `epoch()`.
- Log (schema vẫn 4, chỉ thêm trường): `ai_decision` có thêm `decision` ∈ `applied` / `undone`, và `source`, `entry`, `from_db`,
  `to_db`, `hold_s`, `state`, `ringing`, `undo`; `notch_retune` có `reason: "undo"`; `notch_clear` có `reason: "supervisor_release"`.
  `tools/logstats.py`, `tools/copilot/copilot.py`, `tools/nn/dataset.py` đọc `reason` / `author` như chuỗi tự do: không đổi.

## Kiểm chứng

`AiAction.Refuses*` (một test mỗi lý do), `SupervisorApply.*` (gồm fuzz 10 000 lệnh), `SupervisorRelease.*`, `Hold.*`, `Undo.*`,
`AiMode.SuggestNeverAppliesOnItsOwnAndAnExplicitApplyDoes`; test trạng thái bộ lọc qua `NotchChain` (không `reset()`).
