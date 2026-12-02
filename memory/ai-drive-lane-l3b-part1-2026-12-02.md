# Lane L3b phần 1 — đường áp dụng đề xuất AI và sổ hoàn tác (02/12/2026)

Nền cho nút `ÁP DỤNG` (phần 2). Không có nút nào gọi đường này ở phần 1: 0 dB ở mọi ngõ ra. Bài học:

- **`generation` không phải "thế giới đã đổi".** `startCall` cũng tăng nó, nên so đề xuất đang hiện với nó thì mọi đề xuất cũ ngay lượt gọi kế.
  Dùng `epoch` riêng (chỉ `invalidate()` tăng), đóng dấu vào `ShownProposal`.
- **Cơ chế nhả của spec ("nạp đồng hồ yên lặng tới ngưỡng bậc đầu") với notch đã ở −6 là một lần xoá trực tiếp trá hình** — nhánh "bậc nông nhất → xoá"
  chạy ở tick kế. Nạp ít hơn một bậc cho notch ở −6.
- **Mọi nhánh reinforce đặt `quietMs = 0` cũng phải hạ cờ nhả**, không thì một notch AI phán "sai" mà bin vẫn vang vẫn leo thang theo cờ cũ. Hold chỉ đụng
  đúng một dòng (`quietMs += dt`); đừng chặn bước nhả, vì nhả đã nạp sẵn ngưỡng.
- **Snapshot chỉ làm mới khi có block**: trạng thái sổ hoàn tác phải lấy từ giá trị trả về của controller / `probeNotchByNid` dưới khoá mô hình.
  Một test nói "vừa áp dụng, validator nhìn snapshot cũ" phải `pump` một block trước.
- **Hoàn tác phải khớp `revision`, không chỉ độ sâu** (đào sâu → đổi → về cùng độ sâu bằng đường khác); và phải phục hồi `deepestDb`; hai lần đào sâu
  liên tiếp hoàn tác ngược chuỗi được chỉ khi mục trước theo `revision` mới của mục sau.
- **Test cấu trúc L3a** (`AiMode.TheSupervisorNeverTouchesNotchControllerApi`) cấm tên API đột biến trong `AiSupervisor.*`/`AiAction.*`; phần 1 thêm `AiApplyLedger`
  là file DUY NHẤT ngoài `NotchController` gọi chúng (alias `AiControllerLookup` để header giám sát không phải viết `NotchController*`).
- Lệnh `nid` lấy từ `SnapshotBuffer`; trong test một controller mới cấp nid 1,2,3... theo thứ tự đặt. Tap chết (không `write`) = bộ thang bất động,
  nên fuzz thấy đúng những lệnh do apply sinh ra.
