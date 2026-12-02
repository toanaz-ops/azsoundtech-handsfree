---
name: ai-drive-lane-l3b-part2
description: Lane L3b phần 2 (GUI ÁP DỤNG / sổ hoàn tác) — bảng COPILOT chỉ cao 190 px, ẩn ở 1200x700; các bẫy khi dàn dựng ảnh và test
type: project
---

# Lane L3b phần 2 — bài học không hiển nhiên (02/12/2026)

- **Đo bố cục trước khi thiết kế mục mới.** Ở 1440×920 bảng COPILOT cao 190 px, vùng danh sách 68 px (bảng notch phía trên đã ở
  mức 6 dòng tối thiểu); ở 1200×700 bảng **bị ẩn hẳn** (HEAD, không phải L3b). Hai mục xếp chồng cho một mục 0 px: chung một vùng danh
  sách + công tắc. Test bố cục in ra các số đo (`[layout WxH] ...`) để lần sau không đoán.
- **`explainerBounds_` rỗng + `TextLayout` = chữ xuống dòng từng ký tự** (độ rộng 0): mọi chỗ vẽ chữ trong một `Rectangle` có thể rỗng phải
  bọc `if (! r.isEmpty())`. Ảnh render bắt được, 299 test không.
- **`setNotch(..., Origin::Detector)` ghi `placedBy = Human`** → cột `BY` ra `H`. Muốn `D`/`D>A` dùng `setNotchAuthoredForTest(..., Author::Detector)`.
- **Dò mojibake bằng U+00C3 báo nhầm chữ `Ã` thật** ("ĐÃ ÁP DỤNG"): chỉ dò trên chuỗi không có `Ã` viết hoa, hoặc so bằng đúng.
- **Dàn dựng ảnh qua cửa thật:** `applyShownProposal` / `undoAiEntry` cho sổ và `D>A` / `D>H` thật; độ sâu hiện tại của notch phải đọc
  từ snapshot (detector chạy trên chương trình thật có thể đã đào sâu nó) trước khi tính bậc kế tiếp, không dùng số gõ tay.
  Đề xuất "cũ" được dàn bằng `epoch` cũ, vẫn qua `applyVerdicts()`. Sổ không có "xoá": ảnh dùng sổ phải chụp CUỐI.
- **`ScriptedLauncher` + kết quả `supervise` đi qua `onResult`** là cách duy nhất đưa đề xuất lên sổ như app thật (epoch đóng dấu đúng);
  `setAiProposalsForTest` để epoch = 0 nên mọi dòng dàn kiểu đó mờ vì "cũ" — gán `sp.epoch = supervisor.epoch()`.
- **Nút trong `onClick` của chính nó bị thay:** áp dụng làm dòng rời sổ nên `setProposals` dựng lại dòng; nút cũ nằm ở `retired_` tới lần dựng
  sau, nên một cú bấm = tối đa một lần dựng. Đổi verdict thôi thì cập nhật tại chỗ (không dựng lại).
- Sửa file CRLF bằng script: đọc nhị phân, đổi `\r\n` → `\n`, vá, đổi lại (checkout Windows lẫn LF và CRLF theo từng file).
