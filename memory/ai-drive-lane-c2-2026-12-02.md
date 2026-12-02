# Lane C2 (K1) — mạng nơ-ron làm sâu độ sâu khởi điểm, khoá (02/12/2026)

Cơ chế: `setNetworkActs` + bước 2b trong `placeConfirmed`, `authority`/`assist_threshold` trong file trọng số,
`gate.py --for assist`, `export_assist.py`. Model nhúng vẫn `shadow` nên 0 dB. Bài học không hiển nhiên:

- **Quyền nằm TRONG file mà báo cáo băm.** Đóng dấu `authority: assist` lên một model đã có báo cáo làm sha
  lệch, nên báo cáo của model shadow không chứng minh gì cho file assist. Đường xuất phải ghi **file mới** rồi đánh
  giá lại chính nó (`export_assist.py`); `check_embedded_models.py` chạy lại cả hai cổng trên đúng file nhúng.
  Id `untrained-*` giữ sha ghim, nên thêm trường vào file đó cũng đổi sha — chọn không đổi, thiếu = `shadow`.
- **Test "trội" không được so luồng Retune.** Notch nền tự leo thang −6 → −12 → −18 còn notch đã boost đứng sẵn ở −12,
  nên số sự kiện Retune khác nhau. So tập Set/Clear theo thứ tự, và độ sâu sau **từng block** qua snapshot.
- **Snapshot trễ một runOnce.** `copySnapshot` ngay sau khi lệnh Set được đọc chưa có notch mới; đọc `placedBy`
  từ snapshot phải bơm thêm một block. Đọc độ sâu qua `depthDbForTest` thì không bị.
- **Fixture L3a đã mang `nn_assist: "depth"`** trên dòng `author: network` mà test cũ kỳ vọng bị loại
  (`skipped_other_author == 2`). D8 nói giữ ⇒ test cũ phải đổi nghĩa (1 dòng bị loại, 1 hàng gắn `nn_assist`);
  đó là thay đổi có chủ ý, không phải test vỡ.
- **`import copilot` trong test của `tools/`** trả về thư mục `tools/copilot` (namespace package) khi `tools/` đã nằm
  trên `sys.path`; nạp `copilot.py` bằng đường dẫn (`importlib.util.spec_from_file_location`).
- **Trí nhớ phòng mang boost** (`rememberReleaseLocked` ghi `deepestDb`): một notch boost −12 rồi nhả để lại −12 trong
  5 phút kể cả khi mạng tắt. Độ sâu giữ nguyên; GHI CÔNG đã sửa sau review (D15 mục 9): `MemoryEntry::networkBoosted`
  → lần đặt lại sâu hơn nhờ mục đó ghi `nn_assist: "memory"`, `author: network`. Bài học: mọi đường mà quyết định của
  mạng đi vào trạng thái dùng lại sau này (trí nhớ, preset, cache) phải mang nhãn nguồn, không thì công cụ ngoại tuyến
  đọc nó như bằng chứng độc lập. Cũng: export_assist không được tin sha chép từ meta — phải so với sha file thật, và
  ngưỡng chọn trên tập huấn luyện ghi vào báo cáo, không nhận từ tay người.
- **`TỰ LÁI` vẫn khoá ở giao diện** ⇒ K1 không với tới được bằng tay cho tới L3c, dù model assist có mặt (D15 mục 6). **Cập nhật 1.9.0:** L3c đã mở `TỰ LÁI`; K1 giờ không chạy chỉ vì model nhúng còn quyền `shadow`. Bật `TỰ LÁI` khi đã có model `assist` sẽ vũ trang cả mạng, và câu xác nhận nói rõ điều đó (D21 mục 4).
- Bash tool của phiên có thể báo "unexpected EOF" với heredoc dài chứa dấu nháy: ghi mảnh vào file bằng công cụ Write rồi
  chạy script riêng.
