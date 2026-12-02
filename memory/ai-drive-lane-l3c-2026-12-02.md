# Lane L3c - LLM TỰ LÁI (02/12/2026): bài học không hiển nhiên

- **Bộ đếm giới hạn phải sống ngoài sổ hoàn tác.** `entries_` bị cắt ở 64 mục; giới hạn cuộn 10 phút / 5 phút / cấm sau hoàn tác nằm trong các deque / map có dấu thời gian riêng
  của `AiApplyLedger` (`autoApplied_`, `lastAutoDeepenMs_`, `offLimitsUntilMs_`, `autoUndoMs_`). Đếm từ `entries_` sẽ quên khi sổ cuộn.
- **Cầu dao mang nguyên nhân.** `noteWorldEvent(AiDemotion)` thay cho `invalidate()` trơn ở mọi nơi "thế giới đổi"; kèm lưới theo trạng thái (engine khác AUTO / đang đo) ở `tick()` và đầu `onResult()`
  cho đường không đi qua sự kiện. Hạ phải đổi `requested_` (không chỉ huỷ lượt), nếu không lượt kế bật lại Act.
- **Công tắc dùng chung = cầu dao hạ cả mạng nơ-ron.** Test C2 "armed in Act + AUTO" phải tách thành một app mỗi điều kiện (BYPASS / SOUNDCHECK / đo), vì Act không vào lại được sau cầu dao.
- **Test đồng hồ: nhảy đồng hồ SUPERVISOR, không nhảy đồng hồ sống của detector.** Nhảy cả hai ~121 s rồi bơm một lần làm thang yên lặng xoá notch −6 dB, `retuneNotch` trả `not_found`
  (test đỏ lý do sai). `ActRig` chỉ cộng `jumpMs_` vào đồng hồ supervisor.
- **Bất biến fuzz phải khớp những gì thang thường được làm:** "notch Manual luôn −12" sai vì thang nhả nó hợp lệ; khẳng định "không mục tự động nào trên 8 kHz" mới đúng điều cần.
- **Tiêu chí "có khoá đã lưu" không đúng với `openai_compatible`** (chỉ cần URL): `copilotUsable()` là điều kiện chung của GỢI Ý và TỰ LÁI; ghi ở D19.4.
- **Python validate_state chặt với khoá lạ**: thêm `limits` / khoá theo notch ở Act làm exe đóng băng cũ từ chối tệp và dính cầu dao 3 lượt hỏng; luôn dựng lại exe khi đổi tệp trạng thái.
- **Bẫy công cụ:** Bash heredoc có `\\x` / `\n` trong chuỗi Python làm mất backslash (mojibake, "newline in string literal"); dùng Write cho file chứa backslash, hoặc `chr(92)`.
  Heredoc dài có dấu nháy kiểu '...' lẫn trong văn bản tiếng Việt cũng làm bash báo "unexpected EOF": ghi file bằng Write.
- Ảnh render (`console-ai-act*.png`) đọc được ở 1440 x 920: câu xác nhận nằm trong vùng giải thích, nhãn `AI` / `BẠN` là chữ. Chưa có lượt gọi nhà cung cấp thật nào.

## Vòng sửa D20 (cùng ngày)
- **Một hàm `setX` được gọi mỗi 200 ms KHÔNG được gỡ trạng thái chờ của người dùng chỉ vì nó bị gọi:** `CopilotPanel::setAiMode` gỡ câu hỏi xác nhận vô điều kiện nên TỰ LÁI không bao giờ với tới được; test mức panel đơn lẻ không bao giờ tick giữa hai cú bấm. Test đầu-cuối trên `MainComponent` thật + `timerCallback` mới bắt được.
- **Bẫy khoá phiên:** máy KHỞI ĐỘNG ở BYPASS; "chọn TỰ LÁI khi không ở AUTO thì hạ + khoá" khoá cả phiên trong lần bấm đầu. Từ chối ngay ở cổng chọn; chỉ cầu dao phán đoán mới dính.
- **Khoá theo nid thì notch bị xoá rồi đặt lại đúng bin có ngân sách mới**; khoá theo (slot, làn, bin ±1).
- **Hạn chế `tick()` 500 ms:** test gọi đồng hồ giao diện nhiều lần rồi `requestManualCall` + tick phải đợi > 500 ms thật.
- **Fuzz:** lượt gọi tự động mà test đếm là "thủ công" làm lệch bộ đếm hỏng liên tiếp; lấy `consecutiveFailuresForTest()` của chính supervisor thay vì tự đếm. Heredoc bash có dấu nháy đơn trong văn bản làm bash báo "unexpected EOF": ghi file bằng Write.

