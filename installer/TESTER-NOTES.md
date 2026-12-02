# Ghi chú cho team test — AZ Soundtech Hands-free v1.9.1

## Bản 1.9.1 — giữ lại log có verdict: đã đóng gói

**Âm thanh: y như 1.9.0 (0 dB).** App chỉ giữ một số file log gần nhất rồi xoá file cũ. Từ bản này, file `session-*.jsonl` nào có ít nhất một lần bạn bấm `GOOD` / `FALSE` sẽ **không bị xoá khi dọn log cũ** (giữ tới 200 file như vậy), nên verdict bạn bấm hôm nay vẫn còn đó khi bạn gửi log sau. Mọi thứ khác như 1.9.0 — phần `TỰ LÁI` ngay dưới vẫn áp dụng nguyên.

## Bản 1.9.0 — lane L3c (AI `TỰ LÁI`: AI tự áp dụng, không cần bấm): đã đóng gói

> ### BẮT BUỘC đọc trước khi thử `TỰ LÁI`
> - **Thử ở âm lượng THẤP trước**, có người ngồi tay trên fader, ở **AUTO**. Đây là lần đầu AI tự đổi notch khi không ai bấm.
> - **Chưa có lượt gọi nhà cung cấp AI thật nào được kiểm** (từ L3a tới nay chỉ có thử bằng máy chủ giả). Chúng tôi không biết AI thật sẽ
>   đề xuất gì. **Âm thanh được chặn bởi bộ kiểm viết bằng C++ trong app, không phải bởi AI**: nó chỉ có thể đào sâu một bậc (tối đa 6 dB) ở notch
>   detector đã đặt, giữ, hoặc nhả; không thể đặt notch, xoá thẳng, đổi Q, tăng mức, hay chạm notch khác.
> - **Hãy bấm `GOOD` hoặc `FALSE` trên mọi notch** (GOOD = đúng là hú, FALSE = đặt oan) **và gửi lại log `session-*.jsonl`**
>   (`%APPDATA%\AZSoundtech\HandsFree\logs\`). Đây là việc quan trọng nhất bạn làm được.

**Âm thanh đổi ở bản này CHỈ ở `TỰ LÁI`.** Ở `TẮT` / `BÓNG` / `GỢI Ý` bản này nghe y như 1.8.0.

**Thử thế nào** (Geek mode; cần khoá API đã lưu + đồng ý ở `CÀI AI`; để ở **AUTO**):
1. **Bấm `AUTO` trước** (app khởi động ở BYPASS nên `TỰ LÁI` đang mờ kèm dòng "Chỉ bật TỰ LÁI khi đang ở AUTO."). Rồi bấm `TỰ LÁI`, đọc câu hỏi và bấm `XÁC NHẬN` (hoặc `HỦY`; câu hỏi nằm đó tới khi bạn trả lời). Nút mờ cũng khi thiếu khoá / đồng ý, hoặc máy chủ `http://` không phải máy này (cần `https://`); mỗi lần một dòng nói đúng thiếu gì.
2. Khi AI đề xuất và bộ kiểm chấp nhận, notch đổi **ngay, không cần bấm**: dòng mới ở mục `ĐÃ ÁP DỤNG` mang nhãn `AI` (cú bấm của bạn mang nhãn `BẠN`),
   cột `BY` thành `D>A`. Đề xuất không qua bộ kiểm hiện như gợi ý thường kèm lý do.
3. **Hoàn tác:** nút `HOÀN TÁC` ở dòng `AI` (hoặc `HOÀN TÁC HẾT AI`). Notch đó bị **cấm AI 10 phút** (cùng tần số ở kênh L và R tính là một notch, nên kênh kia cũng bị cấm). **Ba lần hoàn tác mục `AI` trong 10 phút thì `TỰ LÁI` bị KHOÁ tới khi mở app lại — tính ở mọi chế độ**, kể cả khi bạn đã bấm BYPASS hoặc `GỢI Ý` rồi mới `HOÀN TÁC HẾT AI`.
4. Giới hạn: mỗi lượt tối đa 2 đào / 2 giữ / 2 nhả, một hành động mỗi notch; tối đa 6 hành động tự động mỗi 10 phút; một notch chỉ được đào lại sau 5 phút; mỗi notch chỉ được giữ 2 lần mỗi 60 phút. Các giới hạn gắn với chỗ của notch (cùng tần số, bin ±1, không phân biệt kênh L/R), nên xoá notch rồi để detector đặt lại đúng chỗ đó, hay đổi sang notch kênh kia, không làm mới chúng.
5. Công tắc tự về `GỢI Ý` kèm một câu cố định. **Khoá tới khi mở app lại:** AI lỗi 3 lượt liên tiếp; bạn hoàn tác mục `AI` 3 lần trong 10 phút (ở bất kỳ chế độ nào). **Chỉ tắt, bạn bấm bật lại được (qua xác nhận) khi điều kiện đủ lại, và không có gì tự bật lại:** máy rời AUTO hoặc lane M đo; mất khoá / tắt đồng ý / đổi nhà cung cấp, model hay địa chỉ máy chủ; khởi động lại thiết bị, nạp preset, CLEAR ALL.

**Hãy báo cho chúng tôi:** (a) AI nào tự đổi notch mà bạn thấy **sai / nguy hiểm** (kèm giờ để tra log); (b) có tiếng "cạch" khi tự áp dụng không; (c) công tắc
có tự tụt về `GỢI Ý` ngoài ý muốn không, và câu hiện ra nói gì; (d) hộp xác nhận có rõ không; (e) bạn muốn giới hạn chặt hơn hay lỏng hơn.

## Bản 1.8.0 — lane L3b (bạn bấm `ÁP DỤNG` đề xuất của AI, và `HOÀN TÁC`): đã đóng gói

> ### Việc bạn làm được ngay, bản nào cũng vậy
> **Bấm `GOOD` hoặc `FALSE` trên các notch trong mọi buổi test** (GOOD = đúng là hú, FALSE = đặt oan) và **gửi lại các
> file log `session-*.jsonl`** ở `%APPDATA%\AZSoundtech\HandsFree\logs\`. Cần **≥ 300 verdict từ ≥ 6 buổi** thì mới huấn luyện nổi
> model mạng nơ-ron đáng tin. Chi tiết ở mục lane C2 bên dưới.

**Âm thanh đổi ở bản này, nhưng chỉ khi bạn bấm.** Nếu không bấm `ÁP DỤNG` / `HOÀN TÁC` thì bản này nghe y như 1.7.0.

**Thử thế nào** (cần khoá API của bạn đã lưu và đã bật đồng ý ở `CÀI AI`; Geek mode; để ở **AUTO**):
1. Đặt công tắc AI ở `GỢI Ý`. Khi có sự kiện (một tần số bị đặt notch lần thứ 3 trong 10 phút, hoặc một notch chạm trần
   30 s) AI sẽ đưa ra đề xuất; hoặc bấm `PHÂN TÍCH` rồi chờ. Dưới `COPILOT` hiện mục `ĐỀ XUẤT`.
2. Dòng nào có nút `ÁP DỤNG` sáng thì áp dụng được; nút mờ kèm một câu nói vì sao (bình thường, đừng lo).
3. Bấm `ÁP DỤNG` ở một đề xuất **đào sâu**: notch đó sâu thêm **đúng một bậc** (tối đa 6 dB, ví dụ −12 → −18 dB) trong
   khoảng 10 ms, cột `BY` đổi thành `D>A`, một dòng mới hiện ở mục `ĐÃ ÁP DỤNG`.
4. Bấm `HOÀN TÁC` ở dòng đó: notch về đúng độ sâu cũ, cột `BY` thành `D>H`. `HOÀN TÁC HẾT AI` hoàn tác tất cả.
5. `Giữ` không đổi âm lượng (chỉ kéo dài thời gian notch sống). `Nhả` trả độ sâu: **10 s đầu sau cú bấm không có gì đổi**, rồi **một bậc mỗi 10 s** (từ −12 xoá sau 20 s, từ −24 sau 40 s) —
   chỉ thử khi slot không có nguy cơ hú, ở âm lượng thấp trước. Không đào sâu / giữ trên notch đang nhả; không hoàn tác khi đang đo
   soundcheck; mục cũ chờ mục mới hơn của cùng notch.

**Hãy báo cho chúng tôi:** (a) có lần nào bấm `ÁP DỤNG` mà notch đổi **khác** đề xuất không; (b) có tiếng "cạch" khi áp dụng
hoặc hoàn tác không; (c) câu giải thích của nút mờ có sai tình huống không; (d) ở cửa sổ thấp nhất bảng `COPILOT` bị ẩn
(đã vậy từ trước) — bạn có cần nó nhỏ hơn thay vì ẩn không; (e) bất kỳ lúc nào AI "đề xuất" mà bạn thấy nguy hiểm.

**Nói thẳng:** các nhà phát triển **chưa từng chạy một lượt gọi nhà cung cấp AI thật nào** — mọi kiểm thử dùng máy chủ giả.
Bạn có thể là người đầu tiên thấy một đề xuất thật. Chưa nghe thử trên PA thật. `TỰ LÁI` (AI tự áp dụng) vẫn khoá.

## Bản 1.7.0 — lane C2 (mạng nơ-ron làm sâu độ sâu khởi điểm): đã đóng gói, VẪN KHOÁ

**Âm thanh không đổi gì.** Bản 1.7.0 chạy y như 1.6.0 ở mọi nấc của công tắc AI: mạng nơ-ron đi kèm là model
**chưa huấn luyện** nên bị khoá ở quyền `shadow` — nó chỉ chấm điểm và ghi log, **không đào sâu notch nào**.
Mạng chỉ được phép đào sâu (tối đa 6 dB, ở đúng tần số detector đã chọn, trong ít nhất 300 ms đầu) khi có một model
huấn luyện từ nhãn **thật** và đạt cổng độ chính xác ≥ 95 % trên ≥ 60 ca giữ lại. Hiện chưa có nhãn thật nào, nên chưa có model đó.

> ### Việc bạn làm được ngay để mở khoá nó
> **Bấm nút `GOOD` hoặc `FALSE` trên các notch trong mọi buổi test** (GOOD = đúng là hú, FALSE = đặt oan; FALSE còn xoá
> notch) và **gửi lại các file log `session-*.jsonl`** ở `%APPDATA%\AZSoundtech\HandsFree\logs\`.
> Cần **≥ 300 verdict từ ≥ 6 buổi** (session khác nhau, càng nhiều phòng / thiết bị càng tốt) mới huấn luyện nổi một
> model đáng tin. Notch không bấm gì thì không có nhãn. Log có tên thiết bị và phổ của phòng: gửi qua kênh alpha, đừng đăng công khai.

Không có gì mới để bạn nhìn thấy hay bấm trong lane này. Nếu một ngày một bản có model thật, ghi chú của bản đó sẽ nói
rõ; notch do mạng đào sâu sẽ hiện chữ `N` ở cột `BY` (`N>D` nếu detector đào thêm sau đó), và nấc `TỰ LÁI` vẫn do bản L3c mở.

Ngày build: 2026-12-02 (`main` `bd48600`) · gate ctest đạt (1258 test đăng ký) · installer
`AZSoundtech-Handsfree-Setup-1.9.1.exe`.

SHA-256 của Setup 1.9.1: **3995B4A9E5902C0EFF11F4B819443FCE70B33F767052118426CA846A1EBF3F29** · dung lượng: **42 329 199 B (40,4 MB)**.

Bản 1.9.0 (build 2026-12-02, `main` `05e94ee`, gate đạt / 1255 test đăng ký, 42 330 356 B / 40,4 MB) SHA-256
`C1AABB09E22FD3E47F4C4D27BA33265A4427D43195BFDB2B534C825B20671438`

Bản 1.8.0 (build 2026-12-02, `main` `17041db`, gate đạt / 1207 test đăng ký, 42 312 202 B / 40,4 MB) SHA-256
`D44EBAC15FA40BF2109ABC616A4C8E113AE986CB9001F7A0A67A63B06A4EEBC2`

Bản 1.7.0 (build 2026-12-02, `main` `7d7a04e`, gate đạt / 1129 test đăng ký, 42 293 844 B / 40,3 MB) SHA-256
`26808746F2169EB397BB7F72F50B3C85DAC9ABADE59944B59829C335AAD38668`

Bản 1.6.0 (build 2026-11-12, `main` `758fd80`, gate đạt / 1102 test đăng ký, 42 283 543 B / 40,3 MB) SHA-256
`EF4DC8ECD07F2B5DC819B06D42103DB3E4526E9F7423BB445E94677A32CE5FF5`

Bản 1.5.1 (build 2026-11-10, `main` `aee13f0`, gate đạt / 980 test đăng ký, 42 214 075 B / 40,3 MB) SHA-256
`93C25753C2CECFAF83EF9AFE9DD2D98CB23844A5C90FD0D435CD6C470A26CD26`

Bản 1.5.0 (build 2026-11-09, `main` `5d47b9e`, gate 951/951, 42 137 569 B / 40,2 MB) SHA-256
`BA205503520E3890FC24B737E7A01334DF8C67511DABF348D9590A65CB0C16BE` — **đừng dùng ô hỏi AI của bản này, cài 1.5.1**

Bản 1.4.1 (build 2026-11-09 19:23, `main` `7408f73`, gate 847/847, 26 919 339 B / 25,7 MB) SHA-256
`616C62E85FD963CD84E331745770ED85719ABEA6EAAF898928CB552FBD4391BB`

Bản 1.4.0 (build 2026-11-09 18:02, `main` `2628cdf`, gate 833/833, 26 917 930 B / 25,7 MB) SHA-256
`4A627B878A5E84866094F30B3AB5DFC51329811F08A238DBE0038976F95E8D6F`

Bản 1.3.0 (build 2026-09-16, suite 712/712 tại `17f5225`, gate 714/714 ngày 2026-09-17,
26 884 355 B / 25,6 MB) SHA-256
`C844186E2FBDD76EB345F50EDFD4E3FDC4A1025607C741F76B68321E05D05158`

Bản 1.2.0 (đã đóng gói 2026-09-07 21:46, gate 547/547, 26 848 726 byte /
25,6 MB) SHA-256
`F701FFFCF563835EE9BE7D6ECAB623AC46EA0597ADC02B17ACFB3A00389C83F3`

Thư mục này hiện giữ **mọi bản từ 1.1.3 đến 1.8.0** (đóng gói không dọn bản cũ) —
cài bản số cao nhất trừ khi được nhờ test bản cũ.

> **1.6.0: 0 dB ở mọi ngõ ra, ở mọi nấc của công tắc mới.** Bảng `COPILOT` có công tắc `TẮT` / `BÓNG` / `GỢI Ý`
> / `TỰ LÁI` (khoá). Ở `GỢI Ý` app **tự gọi AI bằng khoá của bạn và tốn tiền dù bạn không bấm gì**; đề xuất chỉ
> để xem, không nút áp dụng, AI chưa đụng được notch nào. Mặc định `BÓNG` = hành vi 1.5.1. Xem "Mới trong 1.6.0".
>
> **1.5.1: 0 dB ở mọi ngõ ra — bản sửa cho ô hỏi AI của 1.5.0. Đang dùng 1.5.0 thì cài bản này.**
> Soát lại sau khi phát hành 1.5.0 thấy bốn lỗi ở ô hỏi AI: bộ lọc câu trả lời bỏ lọt phần lớn lời khuyên nguy
> hiểm, khoá trong biến môi trường bị gửi dù màn hình báo "Chưa có khoá", khoá gửi tới `http://localhost` có thể
> đi qua proxy, và tắt đồng ý có lúc không được lưu. 1.5.1 sửa cả bốn — xem mục "Mới trong 1.5.1".
> **Bộ lọc vẫn KHÔNG phải bảo đảm:** đo độc lập cho thấy khoảng 1 trong 5 lời khuyên nguy hiểm diễn đạt tự nhiên
> vẫn lọt. **Coi mọi câu trả lời của AI là lời khuyên chưa được kiểm chứng. Không tăng gain, âm lượng, trần độ
> sâu, không xoá notch, không làm notch nông đi, không tắt / tạm dừng / bypass chống hú, không hạ độ nhạy
> detector chỉ vì AI bảo.** Nút `PHÂN TÍCH` (không dùng AI) không bị ảnh hưởng.
>
> **1.5.0: 0 dB ở mọi ngõ ra.** Không đổi hệ số lọc, gain, buffer, clamp hay quyết định đặt notch. Thêm bảng `COPILOT` (Geek mode), ô hỏi AI bằng khoá của chính bạn, và log ghi thêm ứng viên suýt thành notch — xem mục "Mới trong 1.5.0". **File cài lần đầu kèm một chương trình phụ (`HandsFreeCopilot.exe`): antivirus có thể hỏi.**
>
> **1.4.1: 0 dB ở mọi ngõ ra.** Detector nghe riêng từng làn, và sửa routing một slot không còn đặt lại 7 slot kia — xem mục "Mới trong 1.4.1".
>
> **1.4.0 không đổi DSP/gain/buffer so với 1.3.0**, nhưng **routing lần trước được
> khôi phục tự động lúc mở app → hạ master trước** (xem mục "Mới trong 1.4.0").
>
> **1.3.0 CÓ đụng đường audio, và đây là thay đổi lớn nhất tới nay.** Lần đầu
> tiên app **tự phát tín hiệu ra PA** (nút `ĐO`). **HẠ MASTER TRƯỚC**, mở âm
> lượng nhỏ, và đọc hết mục "Mới trong 1.3.0" bên dưới trước khi cắm vào dàn
> thật. Trong app **không có limiter** — chỉ có một kẹp cứng ±1.0.
>
> **1.2.0 cũng CÓ đụng đường audio**: độ sâu của một notch thay đổi theo thời
> gian — xem mục "Mới trong 1.2.0".

## Mới trong 1.6.0 (so với 1.5.1) — 0 dB ở mọi ngõ ra

Chi tiết: `docs/release-notes/1.6.0-alpha.md`. Không đụng đường audio; không có đường mã nào để AI đặt, chỉnh,
giữ hay nhả notch ở bản này.

1. **Công tắc AI** ở đầu bảng `COPILOT` (Geek mode): `TẮT` / `BÓNG` / `GỢI Ý` / `TỰ LÁI` (`TỰ LÁI` bị khoá, ghi
   `TỰ LÁI: bản sau`). Mặc định `BÓNG`. Kiểm: đổi nấc, dòng giải thích đổi theo; đóng mở app, nấc được nhớ.
2. **`GỢI Ý` tự gọi AI bằng khoá đã lưu trong `CÀI AI`** khi có sự kiện (một tần số bị đặt notch ba lần, notch
   chạm trần, hoặc mỗi 10 phút). **Tốn tiền của khoá bạn dù bạn không bấm gì** — không muốn thì để `BÓNG`.
   Giới hạn: cách nhau ≥ 2 phút (lượt đầu chờ 2 phút sau khi mở app), ≤ 12 lượt/giờ, ≤ 40 lượt mỗi lần mở app,
   mỗi lượt ≤ 90 giây. Ba lượt hỏng liên tiếp → dòng `AI · tạm dừng sau 3 lỗi liên tiếp`; đổi nấc để thử lại.
3. **Đề xuất chỉ để xem:** hiện dưới nhãn `ĐỀ XUẤT chỉ xem ở bản này`, thành dấu rỗng `+A` trên biểu đồ; chỉ
   có `BỎ` / `BỎ HẾT`. Tự biến mất khi không còn đúng; đứng yên khi BYPASS / SOUNDCHECK. **Việc cần bạn giúp
   nhất:** ở `GỢI Ý` có khoá, chạy tới khi có đề xuất — mất bao lâu, đề xuất có hợp lý không; **gửi lại file log
   và ảnh chụp màn hình**. Chưa ai gọi nhà cung cấp AI thật từ máy build.
4. **Rút mạng giữa chừng ở `GỢI Ý`:** chống hú phải chạy y như cũ; bảng chỉ báo một dòng lỗi. Tắt công tắc đồng ý
   trong `CÀI AI`: lượt đang chạy bị huỷ, đề xuất đang hiện bị gỡ, không còn lượt gọi nào sau đó.
5. **Cột `BY` trong `ACTIVE NOTCHES`:** `D` detector, `H` người (gồm preset và `ÁP DỤNG` của soundcheck). Kiểm:
   cột có làm lệch các cột khác không, ở cả slot mono và stereo.
6. `TẮT` cũng dừng mạng nơ-ron chấm điểm. Log lên `log_schema: 4` (thêm `author`, `nid`, sự kiện `ai_*`).
7. Ở cỡ cửa sổ nhỏ nhất bảng `COPILOT` có thể không đủ chỗ cho danh sách đề xuất (dấu `+A` vẫn hiện) — báo lại
   nếu gặp.

## Mới trong 1.5.1 (so với 1.5.0) — 0 dB ở mọi ngõ ra

Chi tiết: `docs/release-notes/1.5.1-alpha.md`. Không đụng đường audio.

1. **Dòng cảnh báo cố định dưới mọi câu trả lời AI:** "AI có thể sai. Đừng tăng gain hay tắt chống hú theo lời
   này." Kiểm: nó có hiện, có đè lên chân `model · N in / M out` không.
2. **Bộ lọc câu trả lời viết lại.** Đo độc lập: lời khuyên nguy hiểm tự nhiên còn lọt 29/145 (bản 1.5.0: 27/32),
   câu an toàn bị chặn nhầm 7/74. **Việc cần bạn giúp nhất:** thấy AI khuyên tăng mức, tắt / tạm dừng chống hú,
   hạ độ nhạy, xoá notch hay làm notch nông đi mà **không bị chặn** — gửi lại nguyên văn câu trả lời. Câu vô hại
   bị chặn cũng gửi lại.
3. **Khoá.** App chỉ dùng khoá đã lưu trong `CÀI AI` (không dùng biến môi trường nữa). Loại "Tương thích
   OpenAI": khoá gắn với máy chủ lúc lưu — **khoá đã lưu bằng 1.5.0 phải lưu lại một lần**; đổi địa chỉ sang máy
   chủ khác thì ô khoá báo "Khoá đã lưu cho địa chỉ khác. Nhập lại khoá.". Khoá Claude không đổi gì.
4. **Tắt công tắc đồng ý luôn được lưu.** Kiểm: nhập địa chỉ sai, tắt công tắc, `ĐÓNG`, mở lại — phải đang tắt.
5. **Gỡ cài đặt hỏi riêng về file khoá API**, kèm đường dẫn đầy đủ, mặc định giữ. Đường này mới được biên dịch
   kiểm, **chưa ai chạy thử**: nếu bạn gỡ cài, báo lại hai hộp thoại hiện ra thế nào và file khoá còn hay mất.
6. **Bộ cài kèm `THIRD-PARTY-NOTICES.txt`** (ghi công phần mềm bên thứ ba) cạnh file exe.
7. **Log có `log_schema: 3`** và trường `nn_score` trên một số dòng: một mạng nơ-ron **chưa huấn luyện** chạy
   bóng, điểm của nó chưa có nghĩa gì và không quyết định nào đọc nó. Việc của bạn không đổi: chấm TRUE / FALSE
   và **gửi lại file `session-*.jsonl`** — cần ít nhất 300 lượt chấm từ ít nhất 6 buổi để huấn luyện.

## Mới trong 1.5.0 (so với 1.4.1) — 0 dB ở mọi ngõ ra

Chi tiết: `docs/release-notes/1.5.0-alpha.md`. Không đụng đường audio.

1. **Bảng `COPILOT`** (Geek mode, góc dưới trái, dưới ACTIVE NOTCHES). Chạy một buổi tới khi có
   ít nhất ba notch, chấm một cái FALSE, bấm `PHÂN TÍCH`: các nhận xét có khớp với việc vừa xảy
   ra không? Bước này không dùng mạng, không dùng khoá, không có model AI.
2. **Lần bấm đầu sau khi cài mất bao lâu?** Chương trình phụ khởi động nguội 1,5–7,5 giây trên
   máy build; antivirus quét có thể làm chậm hơn. **Antivirus có cảnh báo `HandsFreeCopilot.exe`
   không?** Nếu chương trình phụ bị chặn, bảng chỉ hiện một dòng trạng thái, phần chống hú vẫn chạy.
3. **`CÀI AI` + ô hỏi** (tuỳ chọn, cần khoá API của chính bạn). Lớp phủ che cột trái tới khi bấm
   `ĐÓNG`; nút BYPASS bên phải vẫn bấm được. `HỎI` gửi câu hỏi và log buổi diễn (không có audio)
   tới nhà cung cấp bạn chọn. **Chưa có lượt gọi nhà cung cấp thật nào được kiểm** — độ trễ, số
   token và lỗi riêng của từng nhà cung cấp là chưa biết.
4. **Khoá API** được cất bằng DPAPI của Windows: chặn người dùng Windows khác và việc đọc ổ đĩa
   rời, **không** chặn phần mềm độc hại chạy dưới chính tài khoản của bạn — đừng dùng khoá có hạn
   mức lớn để thử. Giới hạn đã biết: các bản sao khoá nằm thoáng qua trong ô nhập được giải phóng
   mà không bị ghi đè số 0.
5. **Bộ lọc câu trả lời của 1.5.0 bỏ lọt phần lớn lời khuyên nguy hiểm** — đã sửa một phần ở 1.5.1, xem trên.
6. **Log buổi diễn có thêm dòng `candidate_features`** (ứng viên suýt thành notch). Bạn không cần
   làm gì khác: cứ chấm TRUE/FALSE như cũ và **gửi lại file `session-*.jsonl`** — đây là dữ liệu
   để huấn luyện bộ phân loại hú / nốt nhạc ở bước sau. Tệ nhất khoảng 1,4 MB mỗi giờ mỗi slot.
7. Thu nhỏ cửa sổ theo chiều cao: bảng `COPILOT` phải biến mất và ACTIVE NOTCHES trông y như cũ.

## Biết trước để không tưởng app hỏng

1. **SmartScreen chặn lần đầu** — file chưa ký số. "More info" → "Run
   anyway". Hành vi đúng của bản unsigned, không phải virus.
2. **Chưa kèm driver ASIO** (licence Steinberg). Không có ASIO thì app chạy
   Windows Audio — vẫn test được mọi thứ, chỉ đừng đo latency thật.
3. **Ô RING RISK — cách đọc (từ 1.1.3 đã có dữ liệu thật).** Chip đọc số của
   detector trên slot đang theo dõi:
   - **N/A** — chưa có gì để nói: detection đang tắt, detector chưa đủ lịch sử,
     hoặc vừa đổi slot / đổi device. **Không phải bug.**
   - **LOW** — có đo, phòng đang yên.
   - **RISING** — có gai đang lên, sắp đặt notch.
   - **CRITICAL** — detector đã vượt ngưỡng đặt notch; thường thấy dòng notch
     mới trong ACTIVE NOTCHES ngay sau, trừ khi bảng đã đầy, bin đó đang bị
     chặn, hoặc đỉnh chưa trụ đủ số frame liên tiếp (persistence).

   Chip đã bước lên thì **giữ 750 ms** trước khi được bước xuống — để nó không
   nháy trên tín hiệu sát ngưỡng. **Khi rig dừng hoặc đang restart, chip đứng
   nguyên ở mức đọc cuối** thay vì về N/A: khoảng trống đã biết của bản này,
   đừng tin chip lúc máy không chạy. Báo lại nếu: chip **đỏ mà không hú**, hoặc
   **hú mà chip vẫn LOW**.

## Mới trong 1.4.1 (so với 1.4.0) — 0 dB ở mọi ngõ ra

Chi tiết: `docs/release-notes/1.4.1-alpha.md`.

1. **Detector nghe riêng từng làn.** Hai mic vào CÙNG một kênh ra, cho hú ở một vòng: chỉ slot
   của vòng đó đặt notch, slot kia không. Báo lại nếu hai slot cùng cắt một tần số.
2. **Sửa routing một slot không đặt lại các slot khác.** Chạy 2 slot, để slot 0 giữ một notch, sửa
   routing slot 1: notch và chip RING RISK của slot 0 phải còn nguyên.
3. **Đổi buffer trong control panel ASIO lúc đang chạy**: sau khi driver chạy lại, mọi chip RING
   RISK phải quay về đọc số (không kẹt N/A) và notch vẫn đặt được.

## Mới trong 1.4.0 (so với 1.3.0) — giao diện, không đổi âm thanh

**Không đổi DSP/gain/buffer.** Cùng cấu hình thì mức ra y như 1.3.0. Chi tiết:
`docs/release-notes/1.4.0-alpha.md`.

1. **Mở lần đầu**: máy đã có preset từ bản trước mở ở **Geek** (như cũ); máy
   mới cài mở ở **Đơn giản** và tự hiện trình cài đặt 3 bước.
2. **App nay nhớ cấu hình** (driver, sound card, rate, buffer, routing, chế độ).
   **Hạ master trước khi mở app trên rig thật** — routing lần trước tự quay lại.
3. **Rút sound card rồi mở app** → mọi đường bị tắt, đèn "Cần cài đặt"; cắm lại
   và chọn đúng card thì routing cũ quay lại. Báo lại nếu app chạy routing cũ
   lên một card KHÁC.
4. **Chế độ Đơn giản**: thử `ĐO PHÒNG` (cùng hộp thoại hạ master như `ĐO`),
   `BẬT CHỐNG HÚ`, `TẮT`. Lúc đang đo, `TẮT` bị khoá — dùng `DỪNG`.
5. Trình cài đặt bước 2: nói vào mic, thanh mức của kênh đúng phải nhảy. Báo lại
   nếu thanh nhảy ở kênh sai.

## Mới trong 1.3.0 (so với 1.2.0) — **HẠ MASTER TRƯỚC**

Bản này app **tự phát tín hiệu ra PA** lần đầu tiên. Từ trước tới giờ nó chỉ
trừ gain khỏi tiếng anh em đưa vào; giờ nó tự bắn một tiếng sweep ra loa để đo
phòng. Đọc hết mục này trước khi cắm vào dàn thật.

1. **HẠ MASTER TRƯỚC.** Sweep phát ở **20 dB dưới toàn thang của hệ, tại vị trí
   master hiện tại của anh em**. Dàn đang chạy show ở mức bình thường thì sweep
   nghe nhỏ hơn chương trình một chút. **Master mở hết thì 20 dB dưới toàn thang
   vẫn là rất to.** Mức đó chỉ chỉnh được **xuống**, không bao giờ lên. Và
   **trong app không có limiter** — giữa sweep và loa chỉ có một cái kẹp cứng
   ±1.0, tức clipper, không phải limiter.

2. **Bấm `ĐO`, xác nhận hộp thoại, rồi để yên.** Kênh ngõ ra đang được đo **im
   hoàn toàn 4,5 giây**, lần lượt từng kênh một. Hệ 4 ngõ ra mất khoảng **18
   giây**; hệ 8 slot stereo (16 kênh ngõ ra) mất khoảng **72 giây**. Hộp thoại
   in đúng con số của dàn đang cắm. **Đừng bấm khi MC đang nói.**

3. **`DỪNG` là nút dừng chính thức.** `Esc` thường cũng ăn nhưng **không bảo
   đảm** — nó chỉ tới được overlay khi overlay đang giữ focus. Từ lúc bấm `DỪNG`
   tới lúc im là khoảng **31 ms ở buffer 64** và **51 ms ở buffer 1024**, cộng
   độ trễ của driver và amp. **Phải KHÔNG có tiếng "cạch"** — ramp tắt 30 ms do
   chính callback audio sinh ra, nên nó chạy xong kể cả khi mọi thứ khác đã
   chết. Nghe thấy "cạch" là **báo lại ngay**.

4. **App chỉ ĐỀ XUẤT. Không gì được đặt cho tới khi bấm `ÁP DỤNG`.** `BỎ`, hoặc
   để hết 20 giây, ném đề xuất đi và không đụng vào notch nào.

5. **⚠️ Lần `ÁP DỤNG` THẬT ĐẦU TIÊN xảy ra trên dàn của anh em.** Không một test
   tự động nào trong dự án đi tới được đường đó — đường `ÁP DỤNG` chỉ chạy được
   khi có GUI thật và device thật. **Mở âm lượng thấp cho lần `ÁP DỤNG` đầu
   tiên.** Sau khi bấm, tối đa 6 bin mỗi làn bị cắt ở `−6 / −12 / −18 / −24 dB`
   (hoặc đúng trần của preset đang chạy, ví dụ `Music` là −10).

6. **Sau `ÁP DỤNG`, bảng báo cáo giữ console tới khi anh em bấm `BỎ`.** Không có
   đồng hồ đếm ngược ở bước này: định tuyến, tuning (Q/DEPTH), và hai nút
   GOOD/FALSE vẫn **khoá** cho tới lúc bấm `BỎ`. Chuyển mode (`AUTO` / `BYPASS`
   / `SOUNDCHECK`) và `CLEAR ALL` thì **dùng được ngay** — cái đó cố ý, để luôn
   có đường thoát. Đó là thiết kế, không phải app treo: **`BỎ` là một cú bấm.**

7. **Băng tin cậy dừng ở 6 kHz.** Sweep đi tới 10 kHz, nhưng một sweep log biên
   độ hằng bơm vào mỗi bin ở 10 kHz **ít hơn 20 dB** so với ở 100 Hz, nên phần
   6–10 kHz app **vẽ mờ** kèm nhãn "độ tin cậy thấp" và **không bao giờ đề
   xuất** cắt ở đó. **Cho chúng tôi biết có đáng mở rộng lên không.**

8. **Vòng hú qua các kênh ngõ ra KHÁC vẫn đóng trong lúc đo.** Loa của chúng vẫn
   đang phát tiếng mic. Phòng sát ngưỡng ở một kênh khác thì sweep **có thể**
   kích nó hú — đó chính là lý do app **từ chối bắt đầu** khi chip `RING RISK`
   đã đọc `RISING` trở lên. App đọc chip của **mọi slot đang bật**, không riêng
   slot đang hiện trên màn hình: bấm `ĐO` mà bị từ chối trong khi chip trên màn
   hình đang `LOW` thì **đúng là như vậy** — một slot khác đang ngân. Không phải
   lỗi.

9. **App tự dừng và nói lý do.** Chín lý do, mỗi lý do một câu riêng dưới đáy
   màn hình, ví dụ "tín hiệu mic quá lớn", "phòng đã hú sẵn trước khi phát",
   "không đo được nền nhiễu", "mất dữ liệu mic". Hai lý do đầu được quyết trong
   **0,5 giây đo nền, trước khi một mẫu sweep nào ra loa** — nên một lần chạy
   trong phòng đang ngân **phải dừng trước khi nghe thấy sweep**. Nghe thấy
   sweep rồi mới dừng là **báo lại ngay**.

10. **Ba câu "không phải phòng sạch".** Một kênh trả về **"không đo được"**
    nghĩa là mic không nghe đủ rõ loa (SNR thấp). **"sai định tuyến"** nghĩa là
    cặp kênh vào/ra của slot đó không hợp lệ với device đang cắm. **"thiếu trần
    cắt"** nghĩa là preset đang chạy không có trần để lượng tử độ sâu — app
    **không** vẽ một đường phẳng 0 dB cho ba trường hợp này, vì đường phẳng
    trông hệt như "phòng rất tốt".

11. **`CLEAR ALL` KHÔNG xoá sổ ledger của lần `ÁP DỤNG` trước.** App nhớ riêng
    một sổ (làn, index, tần số) cho mỗi slot để lần `ĐO` sau dọn đúng notch của
    lần trước. `CLEAR ALL` gỡ notch nhưng không đụng sổ đó. Hệ quả duy nhất nhìn
    thấy được: một lần `ÁP DỤNG` sau đó có thể báo `cleared_previous` lớn hơn số
    notch thật sự vừa gỡ. Không nguy hiểm, nhưng biết trước thì đỡ tưởng lỗi.

12. **Chạy lại `ĐO` chỉ dọn notch của chính lần `ÁP DỤNG` trước đó.** Notch do
    mode `SOUNDCHECK` 15 giây (nút cũ) đặt thì **không bị đụng tới**.

13. **Preset lưu sau soundcheck có mang notch phòng ngừa, nhưng nạp lại thì
    chúng tự nhả.** Nạp lại đưa chúng vào với `Origin::Preset`, nên chúng
    **tự nhả sau 30 giây yên tĩnh** như mọi notch preset khác. Muốn bảo vệ
    phòng ngừa đầy đủ trở lại thì **chạy `ĐO` lại**.

14. **Độ sâu không bao giờ nông hơn slider DEPTH đang để.** Nếu anh em kéo
    slider sâu hơn trong lúc đang xem kết quả, lúc `ÁP DỤNG` app lấy **cái sâu
    hơn** giữa đề xuất và slider. Đây là cái kẹp cuối trước PA.

15. **⚠️ Trong lúc `ĐO`, bộ chống hú TẮT trên MỌI slot.** Không phải chỉ kênh
    đang được quét: suốt cả lần chạy (hệ 16 kênh là ~72 giây) **cả dàn không có
    bảo vệ chống hú**, rồi mới bật lại theo mode đang chạy khi kết thúc. Hộp
    thoại xác nhận có in đúng câu này trước khi anh em bấm. **Phòng bắt đầu hú
    thì bấm `DỪNG` ngay** — trong lúc chạy đó là đường thoát.

**Cần báo lại, theo thứ tự giá trị:**

1. **Mở master lên từng dB cho tới lúc hú, TRƯỚC và SAU `ÁP DỤNG`. Chênh lệch
   đó là con số DUY NHẤT chứng minh tính năng này hoạt động.**
2. Đường `margin` trên màn hình so với một phép đo tham chiếu (REW / Smaart +
   mic đo): **lệch bao nhiêu dB, sai bao nhiêu bin?**
3. Bấm `DỪNG` giữa sweep: bao lâu thì im, **và có tiếng "cạch" không?**
4. 4,5 giây im mỗi kênh có vừa quy trình soundcheck của anh em không? ~72 giây
   có quá dài không?
5. Phòng ồn thì bao nhiêu kênh trả về **"không đo được"**?
6. Ứng viên lane M đề xuất có trùng với bin mà detector thật sự cắt trong show
   sau đó không?


## Mới trong 1.2.0 (so với 1.1.3) — **nghe ở âm lượng thấp trước**

Từ trước tới nay, notch cắt thẳng đúng con số trên slider **DEPTH** (thường
−18 dB) rồi biến mất hẳn sau 30 giây im. Bản này đổi cả hai đầu.

1. **Notch bắt đầu NÔNG rồi mới sâu dần.** Đặt ở −6 dB (−12 nếu đỉnh lên rất
   dốc), rồi cứ **6 dB mỗi 300 ms** chừng nào còn hú. Hệ quả anh em sẽ nghe:
   **một tiếng hú bùng nhanh có thể kêu lâu hơn 1.1.3 khoảng 0,3–0,6 giây**
   trước khi bị cắt hết. **Mở nhỏ âm lượng lần thử đầu.**
2. **Một notch không cần sâu sẽ đứng mãi ở −6 hoặc −12 — đúng, không phải
   lỗi.** Đó chính là cái được của bản này: chỉ cắt đúng lượng phòng cần, tone
   giữ được nhiều hơn.
   **Và đây là điều duy nhất không một test tự động nào trong dự án kiểm tra
   được** — chỉ dàn thật mới trả lời. Nên: **nếu trên dàn của anh em MỌI notch
   đều kết thúc đúng bằng con số trên slider DEPTH, hãy báo lại.** Đó là dấu
   hiệu máy đang đọc sai phổ, không phải chuyện sở thích.
3. **Hết hú thì notch lùi từng bậc, không biến mất một phát.** Bậc đầu ở 30
   giây, mỗi bậc sau cách 10 giây, tới trần thì nhả hẳn. Một notch đã leo tới
   con số trên slider DEPTH cần **30–60 giây** để biến mất, tùy trần: **30 s**
   nếu trần −6 (đã ở đáy, nhả ngay ở bậc đầu), **40 s** từ trần −12 hoặc −10
   (Music), **50 s** từ trần −18 (Speech), **60 s** từ trần −24. **Trong
   khoảng từ 30 giây tới lúc đó, tone tại tần số ấy mất nhiều hơn 1.1.3** —
   1.1.3 đã nhả sạch ở 30 giây rồi.
4. **Phòng đang căng thì notch không lùi.** Đồng hồ nhả đọc **thẳng số của
   detector** (không qua chip): phòng còn căng (≥ ngưỡng RISING) thì đứng yên,
   **không có giới hạn thời gian**, cho **mọi notch của slot đó**, không riêng
   notch đang hú. Chip **RING RISK** trên màn hình là cùng ngưỡng nhưng có
   **hold 750 ms** và chỉ đọc slot đang hiển thị — chip báo LOW ở một slot
   khác không có nghĩa đồng hồ slot đó đang chạy lại; đừng suy đồng hồ từ chip
   của slot bạn không đang xem.
5. **Hú cũ quay lại trong 5 phút thì bị cắt sâu ngay.** App nhớ đúng tần số đó
   đã từng cần sâu bao nhiêu và đặt thẳng vào, không dò lại từ −6 dB.
6. **Không được có tiếng "cạch".** Mọi lần đổi độ sâu đều trải 10 ms. Nghe thấy
   "cạch" hoặc "zip" lúc notch đổi độ sâu là **lỗi phải báo**.
7. **⚠️ Đọc TRƯỚC khi bấm LOAD trên dàn thật: preset trần NÔNG hơn kéo notch
   đang sâu lên ngay.** Nạp một file mà trần thấp hơn trần đang chạy (vd.
   `Music.json` trần −10 dB trong khi rig đang đứng ở −18/−24) kéo **mọi
   notch Detector** đang sâu hơn trần mới lên ngay ở lượt dò kế tiếp — tới
   **+14 dB** năng lượng quay lại đúng tần số vừa hú, ramp 10 ms nên không có
   tiếng "cạch" nhưng vẫn là một cú tăng mức THẬT. Trần SÂU hơn thì không đổi
   gì lúc nạp. **Mở âm lượng nhỏ trước khi bấm LOAD, đừng LOAD giữa bài.**
   Preset/Manual/Soundcheck không bị kéo theo cách này.
8. **Ô Q/DEPTH có thể hiện một số không có trong danh sách.** Sau khi LOAD một
   file mang trần lệch bậc (vd. −10 dB của `Music.json`), ô đó hiện đúng số đó
   bằng chữ thay vì để trống — bình thường, không phải lỗi hiển thị; nó giữ
   nguyên cho tới khi bạn bấm chọn một mục trong danh sách.

**Báo lại ngay** nếu gặp: tiếng "cạch"/"zip" khi notch đổi độ sâu; một tiếng hú
app không bao giờ khống chế được; hoặc một notch **của detector** (dòng có cột
LANE trong ACTIVE NOTCHES, **không** phải notch từ Preset/Manual/Soundcheck)
sâu hơn con số trên slider DEPTH — đường đó không được phép.

Notch từ **Preset, Manual hoặc Soundcheck mang trần riêng của nó** (Q8) và
**được phép** đứng sâu hơn slider: một preset lưu sau khi vừa hú nạp lại ở
`deepestDb`, có thể tới −24 dB, dù slider đang để −6 — đúng là dòng chảy bước 3
của kịch bản test dưới đây. Đó là thiết kế, không phải lỗi. Kèm file log session
trong `%APPDATA%\AZSoundtech\HandsFree\logs\`.

## Mới trong 1.0.5 (so với 1.0.4)

- **Chuỗi preset trọn vẹn.** Installer nay chép sẵn hai preset `Speech` và
  `Music` vào máy; lần đầu mở app tự nạp chúng vào
  `%APPDATA%\AZSoundtech\HandsFree\presets\` — **không bao giờ ghi đè** file
  anh em đã sửa. Dưới mục **INTERFACE** có hai nút mới **LOAD… / SAVE…**:
  LOAD nạp một preset `*.json`, SAVE lưu trạng thái notch đang chạy ra file
  mở lại được. (Preset đóng gói chỉ mang Q/độ sâu mặc định, chưa khóa notch
  nào — nạp xong app vẫn tự dò như thường.)

## Kịch bản test đề nghị (15 phút)

1. Cài → mở app ở **âm lượng nhỏ nhất**.
2. INTERFACE: chọn driver/device → masthead hiện DEVICE OK + CPU %.
3. Kiểm tra preset: mở
   `%APPDATA%\AZSoundtech\HandsFree\presets\` → có `Speech.json` + `Music.json`.
   Bấm **SAVE…** lưu một file, rồi **LOAD…** nạp lại → app không sập, notch
   phản ánh đúng file. (Từ 1.2.0: SAVE ghi độ sâu phòng đã CẦN, không phải bậc
   đang đứng lúc bấm; và LOAD đè lên notch đang sống đi đường ramp mượt 10 ms
   — không xóa filter, không được nghe thấy "cạch" — **chỉ khi** tần số/Q
   trong file khớp đúng notch đang đứng ở cùng index; lệch tần số hoặc Q thì
   vẫn reset như trước, không phải lỗi. LOAD cũng đọc lại **trần** từ file
   [`notchDefaults`] cho mọi slot Global — **mở âm lượng nhỏ trước khi thử
   LOAD `Music.json` (trần −10 dB) trên một rig đang cắt sâu hơn**, xem mục 7
   ở trên.)
4. SOUNDCHECK 15 giây với mic mở → app khóa các đỉnh tìm thấy (bảng ACTIVE
   NOTCHES); hết 15 giây app NGỪNG DÒ (đúng thiết kế) → bấm AUTO để chạy show.
5. AUTO: gây hú nhẹ (mic gần loa, gain thấp) → notch xuất hiện trong ~1 giây,
   marker trên phổ. Nhìn cột độ sâu trong **ACTIVE NOTCHES**: nó phải bắt đầu
   ở **−6** (hoặc −12) rồi đi sâu dần, chứ không nhảy thẳng vào số trên slider
   DEPTH. Hết hú: 30 giây sau nó nông đi một bậc, rồi mỗi 10 giây một bậc, tới
   −6 thì biến mất (**30–60 giây** tổng cộng, tùy bậc nó đang đứng khi hết hú:
   −6 → 30 s; −12 hoặc −10 → 40 s; −18 → 50 s; −24 → 60 s).
6. BYPASS: nghe passthrough trong suốt, không màu.
7. ROUTING: bật thêm slot 02, đổi kênh vào/ra → không click/pop, không sập.
8. Thanh ANALYSER: đổi averaging (0.1 s → 3 s), Peak hold, RANGE (gõ "60",
   "16k") → phổ phản hồi đúng.
9. Rút cáp input giữa chừng → app không crash, DEVICE báo ERROR.
10. Uninstall → thư mục + registry key biến mất sạch.

Báo lỗi kèm: Windows version, card tiếng, bước nào, hiện tượng, screenshot.
