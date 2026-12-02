# Lane L3c - LLM TỰ LÁI: AI tự áp dụng, có giới hạn cứng và cầu dao

> **Mức ra thay đổi dự kiến (expected level change):** `TẮT`, `BÓNG`, `GỢI Ý` **giống hệt L3b** (0 dB khi không ai bấm; lời nhắc gửi model cũng giống hệt từng byte). Chỉ ở `TỰ LÁI`,
> không cần bấm, ở một notch detector đã đặt: **đào sâu tối đa 6 dB (một bậc), dốc 10 ms, không bao giờ sâu hơn trần hiện có, không
> bao giờ trên 0 dB, Q và tần số không đổi**, tối đa một lần mỗi notch mỗi 5 phút và tối đa 6 hành động tự động mỗi 10 phút trên toàn app.
> **Giữ = 0 dB** (tối đa 2 lần mỗi notch mỗi 60 phút). **Nhả** = bậc đầu 10 s sau quyết định, rồi một bậc mỗi 10 s, huỷ khi bin hay slot hú, tối đa một lượt nhả mỗi slot.
> AI không bao giờ đặt notch, xoá thẳng, đổi Q, tăng mức hay chạm notch không do detector đặt.

- `kLlmAiCeiling = Act`. Nấc `TỰ LÁI` chỉ chọn được khi: có khoá đã lưu (tương thích OpenAI: địa chỉ máy chủ hợp lệ) + đồng ý, **máy ở AUTO** (khởi động ở BYPASS!), lane M không đo, máy chủ `https://` hoặc loopback; nếu không thì mờ kèm một câu nói đúng thiếu gì, và chọn bị từ chối ngay (không khoá phiên). `TỰ LÁI` không lưu qua lần mở app (D2); chuyển vào giữa buổi hỏi `XÁC NHẬN` / `HỦY` ngay trong bảng, và câu hỏi **sống qua đồng hồ giao diện** (lỗi cũ: nó mất sau 200 ms nên Act không với tới được).
- Tự áp dụng qua đúng một cửa (nguồn `Autonomous` không còn là tham số công khai: cửa thứ hai không biên dịch), vào sổ với nhãn `AI` (`BẠN` cho cú bấm của người), hoàn tác được. Đề xuất không qua bộ kiểm hiện như gợi ý thường kèm lý do.
- Giới hạn cứng (C++, mỗi cái một test; số trong câu hiện ra lấy từ chính hằng số): mỗi lượt <= 2 đào / 2 giữ / 2 nhả, <= 1 hành động mỗi notch; <= 6 hành động / 10 phút toàn app; <= 1 đào mỗi notch / 5 phút; <= 2 giữ mỗi notch / 60 phút; hoàn tác một mục `AI` cấm notch 10 phút. Giới hạn theo notch gắn với chỗ (slot, bin ±1, không phân biệt kênh L/R), không theo nid.
- Hạ về `GỢI Ý`, một câu cố định mỗi nguyên nhân. **Dính cả phiên (phán đoán):** 3 lượt hỏng liên tiếp; 3 hoàn tác trong 10 phút. **Chỉ hạ, bật lại được qua xác nhận, không tự bật lại (hoàn cảnh):** máy rời AUTO / lane M đo; mất khoá hoặc đồng ý, hoặc đổi nhà cung cấp / model / địa chỉ (kể cả sang cấu hình dùng được); khởi động lại thiết bị / nạp preset / CLEAR ALL. Cầu dao dùng chung công tắc nên mạng nơ-ron cũng mất `TỰ LÁI`.
- Log: `ai_decision.source = "autonomous"`; `ai_decision.refusal` thêm `notch_hold_budget_spent`; dòng `ai_mode` hạ cấp (`from`, `to`, `cause`); schema vẫn 4. Notch do detector đặt rồi AI đào sâu vẫn là một dòng dữ liệu của detector (D8).
- Sidecar `copilot.py`: kiểm chặt `limits` (14 khoá) và `deepen_locked_s` / `off_limits_s` / `holds_left`; số trong lời nhắc đọc từ `limits`; ở Suggest lời nhắc / công cụ giống hệt `origin/main`. **Phải dựng lại exe đóng băng** (`tools/copilot/build_copilot.ps1`); exe cũ từ chối tệp Act.
- Giới hạn đã biết: lượt gọi thủ công hỏng không tính vào cầu dao 3 lượt (không áp dụng gì); mạng nơ-ron có model đủ quyền cần cùng điều kiện Act như LLM.
- Chưa có lượt gọi nhà cung cấp thật nào được kiểm; mô hình đi kèm vẫn khiến mạng nơ-ron không bao giờ tự bật.
- CHƯA merge / chưa đóng gói.

## Vòng sửa sau phase review (D21) - mức ra vẫn 0 dB; giới hạn của AI chỉ chặt hơn

- **Giới hạn theo chỗ giờ không phân biệt kênh L/R** (slot, bin ±1): ở cặp liên kết, hoàn tác / khoảng cách đào 5 phút / ngân sách giữ của notch trái cũng áp cho notch phải cùng tần số. Dấu khoá mang tần số SỐNG của notch, không phải `expect_hz` của model.
- **Cầu dao 3 hoàn tác / 10 phút tính ở mọi chế độ:** bấm BYPASS hoặc `GỢI Ý` rồi `HOÀN TÁC HẾT AI` không né được nữa; khoá tới khi mở app lại.
- **Log:** `ai_assist: "memory"` (dòng `notch_set` có độ sâu khởi điểm do bộ nhớ phòng trả lại từ một lần AI đào) và `ai_assist: "reclamp"` (dòng `notch_retune`); chỉ ghi nguồn gốc, độ sâu không đổi; `logstats.py` không tính vào `detector_deepest_db`.
- **TỰ LÁI + model mạng có quyền `assist`:** câu giải thích và bước xác nhận thêm một câu nói mạng cũng có thể đào sâu bậc đầu của notch mới (không nằm trong `ĐÃ ÁP DỤNG`). Model đi kèm: văn bản không đổi.
- Hủy câu hỏi xác nhận khi đổi nhà cung cấp / model / địa chỉ / khoá; sidecar từ chối `http://` ngoài máy khi chạy Act; `build_copilot.ps1` đòi đúng exit 0 / exit 3 ở các cổng Act.
