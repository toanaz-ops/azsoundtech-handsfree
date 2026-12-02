# Lane L3c - LLM TỰ LÁI: AI tự áp dụng, có giới hạn cứng và cầu dao

> **Mức ra thay đổi dự kiến (expected level change):** `TẮT`, `BÓNG`, `GỢI Ý` **giống hệt L3b** (0 dB khi không ai bấm). Chỉ ở `TỰ LÁI`,
> không cần bấm, ở một notch detector đã đặt: **đào sâu tối đa 6 dB (một bậc), dốc 10 ms, không bao giờ sâu hơn trần hiện có, không
> bao giờ trên 0 dB, Q và tần số không đổi**, tối đa một lần mỗi notch mỗi 5 phút và tối đa 6 hành động tự động mỗi 10 phút trên toàn app.
> **Giữ = 0 dB.** **Nhả** = bậc đầu 10 s sau quyết định, rồi một bậc mỗi 10 s, huỷ khi bin hay slot hú, tối đa một lượt nhả mỗi slot.
> AI không bao giờ đặt notch, xoá thẳng, đổi Q, tăng mức hay chạm notch không do detector đặt.

- `kLlmAiCeiling = Act`. Nấc `TỰ LÁI` chỉ chọn được khi có khoá đã lưu + đồng ý (như `GỢI Ý`); `TỰ LÁI` không lưu qua lần mở app (D2); chuyển vào giữa
  buổi hỏi `XÁC NHẬN` / `HỦY` ngay trong bảng.
- Tự áp dụng qua đúng một cửa (`applyShownProposal`), vào sổ với nhãn `AI` (`BẠN` cho cú bấm của người), hoàn tác được. Đề xuất không qua bộ kiểm hiện
  như gợi ý thường kèm lý do.
- Giới hạn cứng (C++, mỗi cái một test): mỗi lượt <= 2 đào / 2 giữ / 2 nhả, <= 1 hành động mỗi notch; <= 6 hành động / 10 phút toàn app; <= 1 đào
  mỗi notch / 5 phút; hoàn tác một mục `AI` cấm notch 10 phút.
- Cầu dao (về `GỢI Ý` cho tới khi mở app lại, một câu cố định mỗi nguyên nhân): 3 lượt hỏng liên tiếp; 3 hoàn tác trong 10 phút; BYPASS / SOUNDCHECK /
  lane M đo; mất khoá hoặc đồng ý; khởi động lại thiết bị / nạp preset / CLEAR ALL. Cầu dao dùng chung công tắc nên mạng nơ-ron cũng mất `TỰ LÁI`.
- Log: `ai_decision.source = "autonomous"`; dòng `ai_mode` hạ cấp (`from`, `to`, `cause`); schema vẫn 4. Notch do detector đặt rồi AI đào sâu vẫn là một dòng dữ liệu của detector (D8).
- Sidecar `copilot.py`: kiểm chặt `limits` và khoá theo notch của tệp trạng thái Act. **Phải dựng lại exe đóng băng** (`tools/copilot/build_copilot.ps1`); exe cũ từ chối tệp Act.
- Chưa có lượt gọi nhà cung cấp thật nào được kiểm; mô hình đi kèm vẫn khiến mạng nơ-ron không bao giờ tự bật.
- CHƯA merge / chưa đóng gói.
