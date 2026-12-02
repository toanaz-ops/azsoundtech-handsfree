# Lane C2 (K1) — mạng nơ-ron có thể làm sâu độ sâu khởi điểm của notch; KHOÁ trong bản phát hành

> **Mức ra thay đổi dự kiến (expected level change):** bản đóng gói: **0 dB ở mọi ngõ ra, ở mọi nấc công tắc AI,
> mọi mode engine.** Model nhúng là `untrained-fixture-v1` với quyền `shadow`; `NotchController::setNetworkActs` không
> bao giờ được bật với nó.
>
> Cơ chế, ngày một model thật qua cổng `assist`: notch mà detector đã quyết đặt (đã đủ `kConfirmScore`) bắt đầu ở
> **−12 dB thay vì −6 dB** khi điểm mạng ≥ ngưỡng của model — **tối đa 6 dB sâu hơn, ở đúng tần số detector đã chọn,
> trong ít nhất 300 ms đầu**, sau đó bộ thang vẫn đào tiếp như cũ; notch sống lâu thêm khoảng 10 s (một bậc nhả) mỗi
> bậc thêm. **Không bao giờ vượt 0 dB, không bao giờ sâu hơn trần hiện có (`max(depth, ceiling)` vẫn chạy sau), không
> đụng notch Soundcheck, không đặt thêm hay chặn notch nào.** Chỉ ở AUTO, chỉ ở chế độ AI `TỰ LÁI` (nấc này vẫn khoá ở
> giao diện cho tới L3c), chỉ khi lane M không đo.
>
> Chưa nghe thử trên PA thật với một model thật (chưa có model). Đã chứng minh vòng hở bằng test: tập notch đang sống
> y hệt sau từng block, không notch nào nông hơn, có block sâu hơn. Biết rõ: trí nhớ phòng ghi độ sâu của notch lúc
> nhả, nên một notch đã được boost rồi nhả có thể khiến một lần hú lại ở cùng bin trong 5 phút bắt đầu ở −12 dù mạng
> đã tắt (chỉ sâu thêm, trong trần; độ sâu không đổi). Lần đặt lại đó được ghi công cho mạng
> (`author: network`, `nn_assist: "memory"`) chứ không phải detector.

## Gì đổi trong mã

- `CandidateClassifier`: đọc `"authority": "shadow"|"assist"` và `"assist_threshold"` ([0,5; 1,0]) trong file trọng số;
  thiếu / sai / NaN / ngoài miền = `shadow`.
- `NotchController::setNetworkActs (bool, float)`: một atomic relaxed, là thứ AI duy nhất đường detector đọc;
  `placeConfirmed` dời lời gọi chấm điểm lên trên bước chọn độ sâu và thêm bước 2b.
- `MainComponent::refreshNetworkActs()`: bật khi chế độ AI = TỰ LÁI **và** model có quyền assist **và** engine ở AUTO
  **và** lane M không đo; gọi lại mỗi lần đổi chế độ AI, mode engine, trạng thái lane M và mỗi tick.
- Log: `session_start.nn_authority`; dòng `notch_set` của notch bị mạng đào sâu có `author: "network"` và
  `nn_assist: "depth"` (hoặc `"memory"` khi độ sâu khởi điểm đến từ trí nhớ phòng do mạng đào sâu); cột `BY` hiện `N`
  (`N>D` sau khi detector đào thêm).
- Offline (`tools/nn/`): `gate.py --for assist`, `export_assist.py` (đường duy nhất ghi `authority: assist`),
  `check_embedded_models.py` đánh rớt model assist thiếu báo cáo khớp sha; `dataset.py` giữ hàng của notch bị mạng
  đào sâu, gắn `nn_assist` (D8).
- Test: `tests/test_dataroot.cpp` dùng gốc tuyệt đối theo nền tảng (sửa nightly Linux đỏ từ 10/11/2026).

## Kiểm chứng

`NetworkAct.*` (10 test), `NetworkActWiring.*` (2), `CandidateClassifierAuthority.*` (6), `NotchEventToVar.NnAssist...`,
`ShadowClassifier.*` giữ nguyên nghĩa; Python: `tests/test_nn_pipeline.py` (+ phần assist và nn_assist).
