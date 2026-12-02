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

## Vòng sửa phase review (D21, cùng ngày)
- **Cầu dao đếm theo NGUỒN GỐC của hành động, không theo chế độ hiện tại của người dùng.** Bộ đếm hoàn tác chỉ chạy khi chế độ hiệu lực là Act nên "BYPASS / GỢI Ý -> HOÀN TÁC HẾT AI -> AUTO -> TỰ LÁI" né được; khoá phải đặt ngay lúc hoàn tác, ở mọi chế độ.
- **Khoá theo chỗ phải khớp độ mịn mà controller đặt notch:** slot LINKED đặt MỘT notch mỗi làn, nên khoá có làn trong khoá = người dùng "không" với notch trái mà bản sinh đôi phải vẫn được AI đào. Dấu khoá cũng không được lấy từ trường do model ghi (`expect_hz` lệch tới một bin): đọc tần số SỐNG từ controller dưới khoá của nó (`AiApplyResult::hz`).
- **Reclamp cũng "rửa" độ sâu của AI, không chỉ bộ nhớ phòng:** reclamp trả về `deepestDb` mà `retuneNotch` đã hạ, và dòng `notch_retune` ghi tác giả `detector`. Cờ nguồn gốc (`aiAssist`) phải đi cùng cả `notch_set` (từ bộ nhớ) lẫn `notch_retune` (reclamp); `logstats` phải bỏ cả hai khỏi `detector_deepest_db`.
- **Test thuộc tính phải có oracle ĐỘC LẬP với bản ghi của đối tượng được kiểm:** oracle giữ lịch sử (chỗ = tần số controller báo, bỏ làn, bin ±1) riêng và chỉ khẳng định "phải từ chối"; chạy ĐỎ khi hoàn nguyên tạm hai sửa, nên răng là thật. Ngưỡng "đã chạm giới hạn đủ nhiều" đặt theo số đo (34 lần) chứ không theo ước đoán (40 sai).
- **Harness một-làn dựng bằng `primeAndPlace` đặt notch ở CẢ HAI làn (mono = linked):** test reclamp chọn sự kiện phải lọc `lane == 0 && index == slot`, nếu không bắt nhầm sự kiện của làn kia.
- **U+00C3 (`Ã`) là chữ thật trong "ĐÃ ÁP DỤNG":** không dùng nó làm dấu hiệu mojibake cho câu có "ĐÃ"; chỉ U+FFFD.
- **Kiểm đột biến cho test viết sau mã:** hai sửa GUI (F4, F8) viết mã trước test; vô hiệu tạm hai hàm mới, dựng lại, thấy hai test đỏ, hoàn nguyên, dựng lại xanh (không có commit đột biến).
- **Bẫy công cụ lặp lại:** heredoc bash / chuỗi Python có `\\x`, `\f` bị xử lý backslash (thành ký tự điều khiển hình thang); ghi file có backslash bằng Write, hoặc `chr(92)`; mọi lần sửa file CRLF dùng `newline=''` và giữ `\r\n`.
- **Cổng "chỉ đỏ khi exit 2" che một cổng chưa bao giờ chạy thật:** máy chủ giả `smoke_fake_server.py` trả lời MỘT POST rồi thoát; cổng Act dùng lại cổng của lượt supervise nên luôn nhận "connection refused" (exit 3) và vẫn qua. Khi đòi đúng exit 0 (F10), `release-alpha.ps1` 1.9.0 dừng ngay ở đó (không phát hành gì, số phiên bản lùi lại). Sửa: mỗi cổng cần một lượt gọi thì tự bật máy chủ giả của nó. Sửa script kiểm thì CHẠY script đó (đường PyInstaller thật), đừng chạy "hai lệnh tương đương".
