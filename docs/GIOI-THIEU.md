# AZ Soundtech Hands-free — Giới thiệu

> Phần mềm chống hú (feedback elimination) tự động cho âm thanh sự kiện live.
> Windows · Standalone · ASIO · Freeware (quyết định D-07, xem ghi chú cuối).

## Vấn đề

Hú micro (acoustic feedback) là cơn ác mộng của mọi buổi show: micro hái tiếng
của chính loa nó đang phát ra, vòng lặp khuếch đại chạy lên một tần số nào đó và
phát ra tiếng rít sắc như dao. Người xử lý sound truyền thống phải:

1. **Nghe** để nhận ra đang hú,
2. **Suy đoán** tần số hú bằng tai,
3. **Tìm** slider EQ tương ứng,
4. **Cắt** đủ sâu mà không cắt oan dải tần khác,

— tất cả trong vài giây, giữa tiếng hú đang xé tai khán giả.

## Giải pháp

AZ Soundtech Hands-free làm thay 4 bước đó **tự động và liên tục**:

```
Micro ──► Mixer (Wing/iD14...) ──► [Hands-free] ──► Loa/PA
                                        │
                            phát hiện tần số hú trong ~1 giây
                            tự đặt filter notch siêu hẹp đúng chỗ
                            nhả dần từng bậc khi hết hú
```

App cắm vào đường tín hiệu như một thiết bị insert: lấy audio từ bất kỳ audio
interface ASIO nào, phân tích phổ bằng FFT trên một luồng nền, và khi thấy một
tần số đang "vươn lên" thành hú thì đặt ngay một bộ lọc notch cực hẹp đúng tần
số đó — chỉ khoét đúng chỗ hú, gần như không ảnh hưởng chất lượng nhạc.

## Tính năng chính

| | |
|---|---|
| **Phát hiện tự động** | FFT 2048 điểm, chấm điểm "độ nhọn" của đỉnh phổ — phân biệt tiếng hú (một gai duy nhất nhô lên) với nhạc (nhiều đỉnh tự nhiên). Thời gian khóa mục tiêu trong ~1 giây kể từ khi hú đạt ngưỡng |
| **Notch siêu hẹp** | 16 notch/làn, mỗi slot mono (1 làn) hoặc stereo (2 làn), 8 slot — tối đa 256 chuỗi notch. Q chỉnh được 8–50 (mặc định 30). Độ sâu −6 đến −24 dB (mặc định −18) nay là **TRẦN**: notch đặt ở −6 dB (hoặc −12 nếu đỉnh lên dốc) rồi chỉ đào sâu thêm 6 dB mỗi 300 ms chừng nào bin đó còn hú, không bao giờ quá trần. Chỉ mất đúng vài Hz quanh tần số hú |
| **Routing 8 slot** | 8 slot xử lý độc lập, mỗi slot tự chọn kênh vào/ra — không còn cố định stereo in/out. Mặc định chỉ slot 01 bật. **Giới hạn hiện tại: engine chỉ mở 2 kênh vào / 2 kênh ra của interface**, nên mọi slot dùng chung kênh 1–2; slot trỏ kênh 3 trở lên bị tắt (không tự chuyển sang kênh khác). Mở đủ số kênh của interface là một thay đổi đường audio riêng, chưa làm. **Sửa routing một slot chỉ đặt lại đúng slot đó** (detector, bộ nhớ phòng, chip RING RISK của nó đọc N/A một lúc); bảy slot còn lại chạy tiếp không gián đoạn. Đổi device hoặc sample rate vẫn đặt lại cả 8 slot |
| **Stereo độc lập** | Mic hú qua loa trái thì chỉ cắt cánh trái; nút LINK mỗi slot để cắt cả hai bên như trước |
| **Chấm notch để app học** | Mỗi dòng ACTIVE NOTCHES có nút **GOOD** / **FALSE**. FALSE xóa notch ngay và ghi nhãn "cắt oan"; GOOD ghi nhãn "cắt đúng". Nhãn + phổ lúc quyết định vào log session trên máy (không audio) — dữ liệu cho bộ phân loại ở bản sau |
| **Nhả dần theo bậc** | Hết hú 30 giây → nông đi 6 dB; mỗi 10 giây yên tiếp theo nông thêm một bậc; tới trần thì nhả hẳn (**30–60 giây** tùy trần đang đứng: trần −6 là 30 s vì đã ở đáy, −12/−10 là 40 s, −18 là 50 s, −24 là 60 s). Hú quay lại là kẹp ngay về bậc sâu nhất đã từng đứng. Phòng đang căng (chip RING RISK ≥ RISING) thì đồng hồ **đứng yên** — mọi notch của slot đó giữ nguyên bậc chừng nào phòng còn căng |
| **Nhớ phòng 5 phút** | Hú quay lại đúng bin cũ trong 5 phút sau khi nhả hẳn → đặt lại thẳng ở độ sâu đã từng cần, không dò lại từ −6 dB. Bộ nhớ chỉ **làm sâu hơn**, không bao giờ làm nông đi, và **dùng một lần** |
| **Chống báo nhầm harmonic** | Nếu đã khóa tần số F thì bậc harmonics 1.4F–4.1F bị trừ điểm, tránh cắt oan bội số của nốt nhạc |
| **3 chế độ** | **Bypass** (thông tuyến thuần), **Auto** (chạy liên tục), **Soundcheck** (nghe 15 giây đầu show, khóa mọi đỉnh tìm thấy, không tự nhả; hết 15 giây detector tự ngừng dò — bấm **Auto** để chạy tiếp) |
| **Soundcheck đo chủ động (`ĐO`)** | Nút **`ĐO`** riêng (không phải mode `SOUNDCHECK` 15 giây cũ): app **tự phát sweep 100 Hz – 10 kHz trong 3 giây ra từng kênh ngõ ra một** để đo loop gain của phòng **trước khi** phòng kịp hú. Kênh đang đo **im hoàn toàn 4,52 giây** — mọi làn của mọi slot định tuyến vào kênh đó đều bị tắt — nên mỗi kênh ngõ ra mất 4,52 giây; với 2 ngõ ra mà engine hiện mở là **~9 giây** (khi engine mở đủ kênh: 4 ngõ ra ~18 giây, 16 ngõ ra ~72 giây). App **chỉ đề xuất**, không đặt gì cho tới khi bấm **`ÁP DỤNG`**; trên **6 kHz** bản này **vẽ nhưng không đề xuất**. **Hạ master trước**: sweep phát ở 20 dB dưới toàn thang tại master hiện tại, và app không có limiter. Xem mục riêng bên dưới |
| **Chỉnh độ nhạy một nút** | ONE-KNOB RESPONSE: **SAFE** / **BALANCED** / **AGGRESSIVE** (tự chuyển **CUSTOM** khi chỉnh tay); mỗi slot chọn theo tuning **Global** chung hoặc **Custom** riêng |
| **Chọn device trực quan** | Chọn driver/device/sample rate/buffer ngay trong app; hiện latency và trạng thái theo thời gian thực |
| **Preset có sẵn** | `Speech` (Q=40, trần −18 dB — hà khắc cho loa hội thoại) và `Music` (Q=25, trần −10 dB — dịu cho nhạc sống) đúng giá trị trong repo. Trần −10 của Music **tới được**: theo Q13 thang hiệu lực là −6 → −10, bậc cuối chính là trần, nên Music vẫn cắt đủ 10 dB như 1.1.3 chứ không bị lượng tử về −6. Installer chép hai preset vào máy, app tự seed chúng vào `%APPDATA%` lúc first-run (không bao giờ ghi đè file người dùng đã sửa), và GUI có hai nút **LOAD… / SAVE…** dưới mục INTERFACE để nạp/lưu preset (`*.json`). Từ 1.2.0 file lưu ra mang **độ sâu phòng đã cần** (`deepestDb`) và mang cả trần trong `notchDefaults`, nên nạp lại đúng như lúc lưu — nạp một file **có** khối `notchDefaults` đặt lại trần đó cho mọi slot đang dùng tuning Global (slot Custom giữ trần riêng), file **không có** khối đó thì không đụng tới trần đang chạy. **Lưu ý**: một preset lưu sau khi vừa hú sẽ nạp lại notch ở `deepestDb` (có thể tới −24 dB) bất kể slider đang để bao nhiêu — cắt nhiều hơn một file lưu trên 1.1.3, nhưng luôn theo hướng an toàn (chỉ cắt thêm). **⚠️ Cảnh báo, đọc trước khi LOAD trên dàn thật**: nạp một file mà trần NÔNG hơn trần đang chạy (ví dụ `Music.json` trần −10 trong khi rig đang đứng ở −18/−24) kéo mọi notch Detector đang sâu hơn lên ngay ở lượt dò kế tiếp — tới **+14 dB** năng lượng quay lại đúng tần số vừa hú, ramp 10 ms không có tiếng "cạch" nhưng vẫn là một cú tăng mức thật; trần SÂU hơn thì 0 dB ngay lúc nạp. Mở âm lượng thấp trước khi LOAD, đừng LOAD giữa bài. **Bất đối xứng của soundcheck đo chủ động (1.3.0)**: preset lưu sau khi chạy `ĐO` **có** mang notch phòng ngừa, nhưng nạp lại đưa chúng vào với `Origin::Preset` nên chúng **tự nhả sau 30 giây yên tĩnh** như mọi notch preset khác — muốn bảo vệ phòng ngừa đầy đủ trở lại thì **chạy `ĐO` lại** |
| **An toàn theo thiết kế** | Không cấp phát bộ nhớ hay khóa mutex trên đường audio real-time; từ chối độ sâu dương (điều gì sẽ xảy ra nếu một lỗi đánh dấu biến notch thành máy khuếch đại hú?); tự vô hiệu notch khi đổi sample rate khiến notch vượt Nyquist |

## Thông số nhanh

| | |
|---|---|
| Nền tảng | Windows 10/11 64-bit, standalone (không phải plugin) |
| Audio I/O | ASIO (khuyên dùng) hoặc Windows Audio/DirectSound dự phòng |
| Sample rate | Theo device báo về (không phải danh sách cứng) |
| Kênh | 8 slot xử lý độc lập; mỗi slot mono hoặc stereo. Engine hiện mở **2 vào / 2 ra** của interface (kênh 1–2) |
| Độ trễ thêm vào | Vài ms tùy buffer size (app hiển thị số thật) |
| Điểm mù đã biết | Dưới ~117 Hz ở 48 kHz (~107 Hz ở 44.1 kHz, ~234 Hz ở 96 kHz; công thức 5 × sample rate / 2048) do cần 5 bin headroom hai bên cho phép chấm điểm — hú sub-bass vẫn phải xử lý bằng EQ tay |

## Cài đặt & sử dụng

Chạy installer `AZSoundtech-Handsfree-Setup-x.y.z.exe`, mở app, chọn device →
sample rate → buffer nhỏ nhất ổn định. Cấu hình bảng **ROUTING** — mặc định chỉ
slot 01 bật, thêm slot/chọn kênh vào-ra nếu cần — rồi bật **Soundcheck** 15 giây
trước show để "soi" sẵn phòng, sau đó chuyển **Auto** và quên nó đi.

## Theo dõi khi chạy

Masthead hiện **CPU %** và trạng thái **DEVICE** (OK/ERROR) theo thời gian
thực. Màn hình phổ (RTA) có averaging Off/0.1/0.3/0.5/1/3/5/10 s, peak hold và
độ phân giải 1/1–1/3 octave; tab per-slot theo dõi từng slot riêng. Với slot
stereo, bộ chọn **L/R** trên thanh analyser đổi làn đang vẽ, notch của làn phải
vẽ bằng nét đứt kèm nhãn "R", và bảng **ACTIVE NOTCHES** có cột **LANE** cho
biết mỗi notch nằm ở làn nào. Chip **RING RISK** (góc phải thanh
analyser) cho biết phòng đang gần hú tới đâu, đọc thẳng số của detector trên
slot đang theo dõi: **N/A** = chưa có dữ liệu (detection tắt, detector chưa đủ
lịch sử, hoặc vừa đổi slot/đổi device); **LOW** = yên; **RISING** = detector
sắp đặt notch; **CRITICAL** = detector đã vượt ngưỡng đặt notch tại tần số đó —
thường sẽ thấy notch mới trong **ACTIVE NOTCHES** ngay sau, trừ khi bảng đã đầy,
bin đó đang bị chặn (guard), hoặc đỉnh chưa trụ đủ số frame liên tiếp
(persistence). Chip đã bước lên thì giữ ít nhất **750 ms** trước khi được bước
xuống, nên nó không nháy trên tín hiệu sát ngưỡng. Lưu ý một khoảng trống đã
biết: khi rig **dừng hoặc đang restart** thì không còn snapshot nào được publish,
nên chip **đứng nguyên ở mức đọc cuối** thay vì về N/A — đừng tin chip khi máy
không chạy.

## Chấm notch để app học

Thấy app cắt oan một nốt nhạc: bấm **FALSE** trên dòng đó — notch nhả ngay và app ghi
lại "đây là cắt oan". Thấy nó cắt đúng tiếng hú: bấm **GOOD**. Không bắt buộc, nhưng mỗi
lần bấm là một mẫu huấn luyện. Nếu một tiếng hú **quay lại đúng tần số cũ**, dòng đó
hiện lại hai nút trắng: đó là một notch MỚI và nó chờ đánh giá mới, không mang theo
GOOD/FALSE của lần trước. Log nằm ở `%APPDATA%\AZSoundtech\HandsFree\logs\`, một
file mỗi lần mở app, không chứa audio; gửi file khi được hỏi. Nếu app **không ghi được
log** (thư mục bị chặn), dòng trạng thái dưới đáy báo `LOG: khong ghi duoc ...` — app vẫn
chạy bình thường, chỉ là không có file để gửi.

**Mạng neuron nhỏ chạy ngầm (bản kế tiếp, lane C1b).** App có một mạng neuron rất nhỏ
(417 tham số) chấm mỗi ứng viên hú bằng một con số 0–1, ghi vào log dưới tên `nn_score`.
Hiện tại mô hình đó là **CHƯA HUẤN LUYỆN** (`untrained-fixture-v1`, trọng số ngẫu nhiên) nên
con số **chưa có ý nghĩa gì**: nó chỉ chứng minh phần suy luận chạy ổn trên máy của bạn. Nó
**không bao giờ** ảnh hưởng notch hay âm thanh (chạy ở chế độ "bóng": chỉ ghi, không
quyết định — đó là quyền `shadow` của model chưa huấn luyện này; chỉ một model thật qua cổng `assist` mới có thể làm sâu độ sâu khởi điểm của notch, xem lane C2 ở mục AI bên dưới), không hiện trên màn hình, và không có gì rời khỏi máy. Mô hình thật chỉ có
sau khi đủ dữ liệu GOOD/FALSE từ các buổi chạy.

## Soundcheck đo chủ động — nút `ĐO` (1.3.0)

Nút **`ĐO`** là nút riêng, **không phải** mode `SOUNDCHECK` 15 giây cũ (mode cũ
giữ nguyên nghĩa cũ: ngồi nghe và chờ phòng tự hú). `ĐO` làm điều ngược lại —
**app tự phát tín hiệu ra PA để đo phòng trước khi phòng kịp hú.**

**⚠️ HẠ MASTER TRƯỚC.** Sweep phát ở **20 dB dưới toàn thang của hệ, tại vị trí
master hiện tại của bạn**. Dàn đang chạy ở mức bình thường thì sweep nghe nhỏ
hơn chương trình một chút; master mở hết thì 20 dB dưới toàn thang **vẫn rất
to**. App không biết SPL tuyệt đối và không có phép quy đổi nào đúng nếu không
biết gain của bàn và amp — nên đây là câu trung thực duy nhất nói được. Mức phát
chỉ chỉnh được **xuống**. Và **trong app không có limiter**: giữa sweep và
driver chỉ có một kẹp cứng ±1.0 (một clipper toàn thang), độ to thật do fader
master quyết định.

**Một lượt đo, từng kênh ngõ ra một.** 0,5 s đo nền nhiễu → 20 ms chạy đà im
lặng → **sweep log 100 Hz – 10 kHz trong 3,0 giây** → 0,7 s đuôi (đo phần ngân)
→ 0,3 s nghỉ. Tổng **4,52 giây mỗi kênh ngõ ra**, và trong suốt 4,52 giây đó
kênh ấy **im hoàn toàn**: **mọi làn của mọi slot** định tuyến vào kênh đó đều bị
tắt, không phải chỉ một `(slot, làn)` — vì nhiều slot cộng dồn lên cùng một kênh
ra, tắt một cặp thì vòng hú của kênh đó vẫn đóng. Engine hiện mở 2 ngõ ra nên một
lần đo mất khoảng **9 giây**; khi engine mở đủ kênh, 4 ngõ ra mất khoảng **18 giây**,
16 ngõ ra khoảng **72 giây**. Hộp thoại xác
nhận in đúng con số của rig đang cắm trước khi bạn bấm. **Đừng bấm `ĐO` giữa lúc
MC đang nói.**

**Detector nghe riêng từng làn (HW-174.Q2).** Khi nhiều slot cùng ra một kênh, tiếng ra vẫn là tổng của các làn (mức đổi 0 dB), nhưng mỗi detector giờ nghe đúng tín hiệu sau notch của làn mình, nên hú ở vòng của slot 1 chỉ sinh notch ở slot 1.

**Vòng hú qua các kênh ngõ ra KHÁC vẫn đóng** trong lúc đo — loa của chúng vẫn
đang phát tiếng mic. Vì vậy app **từ chối bắt đầu** khi chip `RING RISK` đã đọc
`RISING` trở lên, và vẫn giữ đủ bộ tự hủy trong lúc chạy. App đọc chip của **mọi
slot đang bật**, không riêng slot đang hiện trên màn hình — nên một phòng đang
ngân ở slot 1 vẫn chặn được lần đo, kể cả khi console đang xem slot 0.

**⚠️ Trong suốt phép đo, bộ chống hú TẮT trên MỌI slot** — không phải chỉ kênh
đang được quét. `ĐO` tắt detection trên cả dàn suốt cả lần chạy (hệ 16 kênh là
~72 giây), rồi mới trả lại theo mode đang chạy khi kết thúc. Hộp thoại xác nhận
in đúng câu đó trước khi bạn bấm. **Phòng bắt đầu hú giữa chừng thì bấm `DỪNG`
ngay** — trong lúc chạy đó là đường thoát.

**App đo gì.** So phổ mic thu được với phổ sweep đã phát, trừ nền nhiễu, ra
`H_dB` từng bin. Màn hình vẽ **`margin = −H_dB`** — biên còn lại trước khi bin đó
hú; `H_dB ≥ 0` nghĩa là bin đó **đã** hú được. **Băng tin cậy là 100 Hz – 6
kHz**: sweep đi tới 10 kHz nhưng một sweep log biên độ hằng bơm vào mỗi bin ở
10 kHz **ít hơn 20 dB** so với ở 100 Hz, nên 6–10 kHz được **vẽ mờ** kèm nhãn
"độ tin cậy thấp" và **không bao giờ được đề xuất**.

**App chỉ ĐỀ XUẤT — không đặt gì cả cho tới khi bạn bấm `ÁP DỤNG`.** `BỎ`, hoặc
để hết 20 giây, ném đề xuất đi và không đụng vào notch nào. Khi `ÁP DỤNG`:

- độ sâu rơi đúng bậc **−6 / −12 / −18 / −24 dB**, hoặc **chính trần preset** khi
  trần nông hơn (ví dụ `Music.json` trần −10), tối đa **6 bin mỗi làn**;
- độ sâu thật đặt xuống là **cái sâu hơn** giữa đề xuất và slider DEPTH đang để —
  kéo slider sâu hơn trong lúc xem kết quả thì lúc `ÁP DỤNG` app theo slider;
- bin đã có notch sống trong **±1 bin** — kể cả notch vừa do chính lượt này đặt —
  **bị bỏ qua**, không đè lên;
- chạy `ĐO` lại chỉ **dọn đúng những notch của lần `ÁP DỤNG` trước**: app giữ
  một sổ `(làn, index, tần số)` cho mỗi slot. Notch do mode `SOUNDCHECK` 15 giây
  đặt **không bị đụng tới**.

**Console bị khoá ở hai mức.** Trong lúc đo (`ĐANG ĐO`): khoá hết. Lúc đang xem
kết quả và sau khi `ÁP DỤNG`: chuyển mode (`AUTO`/`BYPASS`/`SOUNDCHECK`) và
`CLEAR ALL` **dùng được ngay** — luôn phải có đường thoát — còn `ĐO`, `PRESET
LOAD/SAVE`, định tuyến (LINK/width/kênh), tuning (Q/DEPTH) và hai nút GOOD/FALSE
vẫn **khoá**. **Bảng báo cáo sau `ÁP DỤNG` giữ console tới khi bạn bấm `BỎ`** —
không có đồng hồ đếm ngược ở bước này, vì kết quả "đã gỡ N notch cũ mà không đặt
lại được cái nào" là thứ không bao giờ được biến mất im lặng.

**Ba câu KHÔNG có nghĩa là "phòng sạch".** *"không đo được"* = mic không nghe đủ
rõ loa (SNR thấp). *"sai định tuyến"* = cặp kênh vào/ra của slot không hợp lệ với
device đang cắm. *"thiếu trần cắt"* = preset đang chạy không có trần để lượng tử
độ sâu. Cả ba hiện thành **câu riêng**, không thành một đường phẳng 0 dB — đường
phẳng trông hệt như "phòng rất tốt".

**Chín lý do app tự dừng**, mỗi lý do một câu riêng trên màn hình: bạn bấm `DỪNG`
· `Esc` · mic quá lớn · **phòng đã hú sẵn trước khi phát** · **không đo được nền
nhiễu** · mất dữ liệu mic · thiết bị hoặc định tuyến đổi giữa chừng · thiết bị
báo lỗi · thiết bị dừng. Hai lý do in đậm được quyết **trong 0,5 giây đo nền,
trước khi một mẫu sweep nào ra loa**: cổng nền so độ nhọn phổ với **đúng ngưỡng
peakiness detector đang dùng** (mặc định 10,0, đọc một lần lúc bắt đầu), giới hạn
trong băng 100 Hz – 6 kHz, và **hỏng theo hướng đóng** — không chấm được khung
nào thì dừng chứ không đoán là phòng sạch. `DỪNG` là đường dừng chính thức
(`Esc` chỉ là tiện lợi); từ lúc bấm tới lúc im là **≤ 31 ms ở buffer 64** và
**≤ 51 ms ở buffer 1024**, cộng độ trễ driver/amp, và ramp tắt do chính callback
audio sinh nên không có đường cắt phựt.

## Hai chế độ giao diện: Đơn giản ⇄ Geek (1.4.0, lane U)

App có hai mặt, chuyển qua lại bằng một nút nhỏ ở góc phải trên (`GEEK` ở chế
độ Đơn giản, `ĐƠN GIẢN` ở chế độ Geek). App nhớ lần cuối bạn dùng mặt nào.

**Đơn giản** — cho người chỉ cần app chạy:

- Một **đèn lớn nói bằng câu**: "An toàn", "Đang chặn 3 điểm", "Sắp hú",
  "Đang hú — đang xử lý", "Đang TẮT", "Cần cài đặt". Không có số dB hay Hz.
- **Ba nút**: `ĐO PHÒNG` (chính là `ĐO` của lane M, cùng hộp xác nhận hạ
  master), `BẬT CHỐNG HÚ` (= AUTO), `TẮT` (= BYPASS). Lúc đang đo, nút trái
  thành `DỪNG` và `TẮT` bị khoá — y như `BYPASS` trong Geek; khi có kết quả,
  hai nút trái thành `ÁP DỤNG` / `BỎ`.
- **Trình cài đặt 3 bước** tự mở khi chưa có gì được cài: chọn sound card →
  chọn kênh mic (nói vào mic, thanh mức của kênh đúng sẽ nhảy) → chọn kênh ra.
  Kết quả là một đường xử lý (slot 01); nếu đang có nhiều đường, app hỏi trước
  khi thay. Chạm vào đèn "Cần cài đặt" để mở lại.

**Geek** — console đầy đủ như trước, không đổi gì.

**App nay nhớ cấu hình** (`%APPDATA%\AZSoundtech\HandsFree\settings.json`):
chế độ giao diện, driver, sound card, sample rate, buffer và bảng routing. Lần
sau mở là đúng như lần trước. Nếu sound card đã lưu **không còn cắm**, app
**không** chạy routing cũ lên card khác — mọi đường bị tắt, đèn báo "Cần cài
đặt", và cấu hình đã lưu được giữ nguyên cho tới khi bạn cài lại. Máy mới cài
mở ở chế độ Đơn giản; máy đã có preset từ bản trước mở ở Geek.

Không đổi gì ở phần xử lý âm thanh: cùng một cấu hình thì mức ra y như 1.3.0.

## Bảng COPILOT — nhận xét về buổi diễn (bản kế tiếp, lane L2a)

Ở chế độ Geek, góc dưới bên trái, ngay dưới ACTIVE NOTCHES có bảng `COPILOT` với
nút `PHÂN TÍCH`. Bấm nút, app đọc log của buổi đang chạy và liệt kê nhận xét bằng
câu người, mỗi nhận xét kèm một lời khuyên:

- một tần số hú đi hú lại;
- notch đã chạm trần độ sâu;
- nhiều notch chồng sát nhau;
- notch dồn dập trong một phút;
- tỉ lệ notch bị chấm FALSE cao;
- nhiều notch chưa ai chấm;
- log bị mất sự kiện.

Bảng chỉ chạy khi bạn bấm, và không tự làm mới. Lời khuyên **không bao giờ** bảo
tăng gain, tăng trần hay tắt chống hú. Nút `PHÂN TÍCH` không dùng mạng, không cần khoá
API và chưa có AI nào tham gia: nhận xét do luật cố định tính ra.

Phần phân tích là một chương trình riêng (`copilot\HandsFreeCopilot\`, khoảng
19 MB) do trình cài đặt chép vào cùng app. App gọi nó ở độ ưu tiên thấp và chờ
tối đa 30 giây. Nếu nó thiếu, chậm hoặc bị phần mềm diệt virus chặn, bảng chỉ hiện
một dòng trạng thái; âm thanh không liên quan. Cửa sổ quá thấp thì bảng tự ẩn và
ACTIVE NOTCHES giữ nguyên như trước.

Không đổi gì ở phần xử lý âm thanh: mức ra không đổi.

### Hỏi AI (bản kế tiếp, lane L2b)

Dưới đáy bảng COPILOT có một ô `Hỏi về buổi diễn này…` và nút `HỎI`. Gõ câu hỏi rồi bấm
`HỎI` (hoặc Enter): app gửi câu hỏi cùng dữ liệu log của buổi đang chạy tới nhà cung cấp AI
bạn chọn, rồi hiện câu trả lời ngay trong bảng (cuộn được nếu dài). Dòng chân dưới câu trả
lời ghi model và số token đã dùng. Chờ tối đa 2 phút; trong lúc chờ nút thành `HUỶ` để dừng.
Bảng chỉ hỏi khi bạn bấm, không tự hỏi.

**Cài đặt lần đầu.** Bấm `CÀI AI` ở dòng tiêu đề: một lớp phủ che cột trái (danh sách notch và
bảng COPILOT) cho tới khi bấm `ĐÓNG`; cột phải và nút BYPASS không bị che, âm thanh vẫn chạy
bên dưới. Ở đó chọn nhà cung cấp (`Claude (Anthropic)` hoặc `Tương thích OpenAI` — phủ OpenAI,
OpenRouter, Gemini và Ollama tại máy), model, địa chỉ (chỉ cho loại tương thích OpenAI), dán
khoá API rồi `LƯU KHOÁ`, và tích ô đồng ý. Chưa tích đồng ý, hoặc Claude mà chưa có khoá, thì
bấm `HỎI` chỉ hiện "Chưa cài AI. Bấm CÀI AI.". Nhà cung cấp, model, địa chỉ và việc đồng ý được
nhớ trong `settings.json`; **khoá thì không bao giờ nằm trong settings hay log**.

**Cái gì được gửi đi.** Câu hỏi của bạn và dữ liệu log buổi diễn (sự kiện notch, tần số, mức,
verdict — không có âm thanh), tới đúng nhà cung cấp bạn chọn, và chỉ khi bạn bấm `HỎI`.

**Câu trả lời AI là lời khuyên chưa kiểm chứng.** Dưới mọi câu trả lời có một dòng cố định: "AI có thể
sai. Đừng tăng gain hay tắt chống hú theo lời này." Mọi câu trả lời, của nhà cung cấp nào, còn đi qua
một bộ lọc bằng mã: câu có vẻ khuyên tăng gain, tăng âm lượng, mở to hơn, đặt mức, nâng trần, xoá notch,
tắt hay bypass chống hú — và câu trả lời viết bằng chữ không phải Latin — bị thay bằng một câu cố định
("Câu trả lời của mô hình đã bị chặn…"). Đây là bộ lọc cụm từ, **không phải bảo đảm**. Đo độc lập ngày
10/11/2026 bằng câu mà người viết bộ lọc chưa từng thấy: **khoảng 1 trong 5 lời khuyên nguy hiểm diễn đạt tự
nhiên vẫn lọt** (29/145; bản 1.5.0 lọt 27/32), nhiều nhất là lời khuyên làm yếu chống hú theo cách vòng
("tạm dừng bộ khử hú", "hạ độ nhạy của detector", "nâng ngưỡng phát hiện", "chuyển sang chỉ SOUNDCHECK") và
làm notch nông đi; và **khoảng 1 trong 10 câu an toàn bị chặn nhầm** (7/74) — hỏi lại hoặc đổi model. Ba
vòng sửa không kéo tỉ lệ lọt xuống dưới mức đó, nên thứ bảo vệ bạn là dòng cảnh báo và chính bạn, không phải
bộ lọc.

**Khoá nào được gửi, tới đâu.** App chỉ gửi khoá bạn đã lưu trong `CÀI AI`; khoá trong biến môi trường
không được dùng. Khoá của loại "Tương thích OpenAI" gắn với máy chủ lúc lưu (giao thức + tên máy + cổng):
đổi địa chỉ sang máy chủ khác thì ô khoá báo "Khoá đã lưu cho địa chỉ khác. Nhập lại khoá." và khoá cũ
không được gửi. Khoá lưu bằng bản 1.5.0 cho loại này phải lưu lại một lần. Địa chỉ `http://` (máy nội bộ)
không đi qua proxy; địa chỉ có `user:pass@` bị từ chối. Tắt công tắc đồng ý luôn được lưu ngay.

**Khoá được cất thế nào.** Khoá được mã hoá bằng DPAPI của Windows theo tài khoản Windows đang
dùng và ghi vào `%APPDATA%\AZSoundtech\HandsFree\copilot-credentials.json`. DPAPI chặn người
dùng Windows khác và việc đọc ổ đĩa rời; nó **không** chặn phần mềm độc hại đang chạy dưới chính
tài khoản của bạn. Gỡ cài đặt hỏi riêng, kèm đường dẫn đầy đủ, có xoá file khoá này không (mặc định giữ); đã chọn giữ thì
xoá preset cũng không đụng tới nó. Trên hệ điều hành khác Windows, ô khoá bị tắt ("Cất khoá chỉ có trên
Windows."). Chưa có lượt gọi nhà cung cấp thật nào được kiểm tra trong bản này.

Không đổi gì ở phần xử lý âm thanh: mức ra không đổi.

## AI và notch — chế độ, đề xuất, ai làm gì (bản kế tiếp, lane L3a)

Ở Geek mode, đầu bảng `COPILOT` có một công tắc bốn nấc cho AI:

| Nấc | AI làm gì | Âm thanh |
|---|---|---|
| `TẮT` | Không chạy. Detector làm việc như thường. | không đổi |
| `BÓNG` (mặc định) | Mạng nơ-ron chấm điểm từng ứng viên và ghi vào log. | không đổi |
| `GỢI Ý` | Thêm: AI (LLM, dùng khoá của bạn) tự xem buổi diễn khi có sự kiện và **đề xuất**. | đổi **chỉ khi bạn bấm `ÁP DỤNG`** (xem dưới) |
| `TỰ LÁI` | AI tự áp dụng. **Chưa có ở bản này** — nấc bị khoá, cạnh công tắc ghi `TỰ LÁI: bản sau`. | — |

**Mạng nơ-ron và độ sâu khởi điểm (lane C2 — khoá, 0 dB trong bản này).** Khi mạng nơ-ron có model **thật** qua
cổng `assist` (≥ 60 dòng giữ lại, ≥ 95 % trong đó là hú thật — chưa có model nào, vì chưa có đủ nhãn thật), nó được
phép làm đúng một việc ở nấc `TỰ LÁI`: với notch mà **detector đã quyết đặt** và đã đủ điểm xác nhận, nếu mạng rất
chắc đó là hú thật thì notch bắt đầu ở bậc −12 dB thay vì −6 dB. Tập notch, tần số, Q, thời điểm đặt không đổi;
mạng không bao giờ đặt thêm hay chặn một notch; không bao giờ sâu hơn trần của bạn; không đụng notch của
Soundcheck; chỉ có hiệu lực ở AUTO. Mức đổi tối đa là 6 dB sâu hơn trong ít nhất 300 ms đầu (sau đó bộ thang vẫn tự
đào tiếp như cũ), và notch sống lâu thêm khoảng 10 giây mỗi bậc thêm. Notch như vậy mang `N` ở cột `BY`
(`N>D` nếu detector đào thêm sau đó) và dòng log có `nn_assist: "depth"`. **Model đi kèm là `untrained-fixture-v1` với
quyền `shadow`, nên ở bản này cơ chế này không bao giờ bật, ở mọi nấc.** Muốn có model thật, team test cần bấm
`GOOD` / `FALSE` trên các notch và gửi lại log — xem `installer/TESTER-NOTES.md`.

**AI không tự đụng vào notch; người bấm thì mới đổi (lane L3b).** Mỗi dòng `ĐỀ XUẤT` có nút `ÁP DỤNG` và
`BỎ`. `ÁP DỤNG` sáng khi bộ kiểm của app nói đề xuất đó áp dụng được **ngay lúc này**; khi không, nút mờ đi và dưới
dòng có **một câu cố định** nói vì sao (ví dụ "Chỉ áp dụng được ở chế độ AUTO.", "Đề xuất đã cũ: thiết bị hoặc cấu
hình vừa đổi.", "Còn nguy cơ hú, chưa nhả được."). Một cú bấm = **một đề xuất, tối đa một bậc**, không hỏi lại
(vì hoàn tác được). Mọi chữ trên nút và câu từ chối là chữ cố định của app, không phải lời của AI. Mức ra đổi **chỉ
khi bạn bấm**, và theo từng loại:

- **Đào sâu:** sâu thêm đúng một bậc của thang −6 / −12 / −18 / −24 dB (**tối đa 6 dB**), ở một notch detector đã
  đặt, dốc 10 ms, không bao giờ vượt trần hiện có.
- **Giữ:** **0 dB lúc bấm.** Notch chỉ không bị nhả trong 30–600 s.
- **Nhả:** trả lại độ sâu: **10 s đầu sau cú bấm không đổi gì**, rồi **một bậc mỗi 10 s**; từ chối khi slot đang có nguy cơ hú;
  huỷ nếu nguy cơ hú nổi lên. Không đào sâu / giữ trên notch đang nhả; hoàn tác chỉ trả một bậc mỗi lần.

**Hoàn tác.** Bảng `COPILOT` có hai mục chung một vùng danh sách, chuyển bằng công tắc ở hàng tiêu đề: `ĐỀ XUẤT`
và `ĐÃ ÁP DỤNG` (mới nhất ở trên, cuộn được). Mỗi dòng đã áp dụng cho biết nó đã làm gì (ví dụ `Đào sâu notch
3.2 kHz: −9.0 dB → −12.0 dB`) và trạng thái: `đang áp dụng` (có nút `HOÀN TÁC`), `đã hoàn tác`, `đã bị thay` (notch
đã đổi sau đó nên app không dám đưa về) hoặc `không hoàn tác được` (một lần nhả đã chạy xong: notch đã xoá, chỉ có
thể đặt lại). `HOÀN TÁC HẾT AI` đi ngược sổ, mới nhất trước. Hoàn tác khi bin đang rung vẫn được phép (nó là thao
tác của người, dốc 10 ms), nhưng dòng trạng thái báo "Đã hoàn tác, nhưng notch này còn rung. Theo dõi." Kết quả
mỗi cú bấm hiện thành một câu trên dòng trạng thái khoảng 8 giây. Khi có đề xuất hoặc mục sổ, dòng giải thích của nấc
`GỢI Ý` nhường chỗ cho danh sách (bảng này thấp: 190 px ở cửa sổ 1440×920). **Ở cửa sổ thấp nhất (1200×700) bảng
`COPILOT` bị ẩn hẳn** — như trước lane L3b — nên không thấy và không áp dụng được đề xuất; kéo cao cửa sổ lên.

**AI tự lái (lane L3c — có từ bản 1.9.0 alpha).** Nấc `TỰ LÁI` của công tắc AI chỉ chọn được khi **cùng lúc**: có khoá API đã lưu (nhà cung cấp tương thích OpenAI thì cần địa chỉ máy chủ hợp lệ, không cần khoá) và đã bật đồng ý gửi dữ liệu; **máy đang ở AUTO**, lane M không đo, không có hộp xác nhận soundcheck đang chờ; và địa chỉ máy chủ là `https://` hoặc `http://` tới chính máy này (`localhost`, `127.x.x.x`, `[::1]`). Thiếu điều gì thì nút mờ và một dòng cố định nói đúng điều đó ("Chỉ bật TỰ LÁI khi đang ở AUTO." khi máy đang ở BYPASS; máy **khởi động ở BYPASS**, nên phải bấm AUTO trước). **Mở app lại luôn về `GỢI Ý`**: `TỰ LÁI` không được lưu qua lần mở. Chuyển sang `TỰ LÁI` giữa buổi hỏi lại một lần ngay trong bảng (không phải hộp thoại của hệ điều hành, nút `XÁC NHẬN` / `HỦY`) bằng một câu cố định nói AI được làm gì; câu hỏi **không tự mất** khi đồng hồ giao diện chạy, chỉ mất khi bạn chọn nấc khác, bấm `HỦY`, hoặc điều kiện ở trên không còn. Khi `TỰ LÁI` đang chạy và ở AUTO, mỗi đề xuất AI mà bộ kiểm của app chấp nhận được áp dụng **ngay, không cần bấm**, qua đúng một cửa như cú bấm của người, và nằm trong sổ `ĐÃ ÁP DỤNG` với nhãn `AI` (cú bấm của bạn mang nhãn `BẠN`; nhãn là chữ, không phải màu), hoàn tác được. Mức ra: **đào sâu tối đa 6 dB (một bậc), dốc 10 ms, không vượt trần, không trên 0 dB, Q và tần số không đổi; giữ = 0 dB; nhả = bậc đầu sau 10 s rồi mỗi 10 s một bậc, huỷ nếu bin hay slot hú.** AI không bao giờ đặt notch mới, xoá thẳng, đổi Q, tăng mức, hay chạm notch không do detector đặt. Giới hạn cứng trong C++ (model cũng được báo trong tệp trạng thái, nhưng chỉ C++ chặn âm thanh): mỗi lượt <= 2 đào, <= 2 giữ, <= 2 nhả và <= 1 hành động mỗi notch; <= 6 hành động tự động trong 10 phút trên toàn app; <= 1 lần đào mỗi notch trong 5 phút; **<= 2 lần giữ mỗi notch trong 60 phút**; một mục `AI` bạn hoàn tác thì notch đó cấm AI 10 phút. Các giới hạn theo từng notch gắn với **chỗ** của notch (slot, bin ±1, **không phân biệt kênh L/R**: cùng tần số ở hai kênh của một cặp liên kết là một notch), nên notch bị xoá rồi detector đặt lại đúng bin đó, hay notch kênh kia, vẫn mang giới hạn cũ. Đề xuất không qua bộ kiểm không bị xếp hàng: nó hiện như một gợi ý bình thường kèm lý do từ chối. **Hạ về `GỢI Ý`**, một câu cố định cho từng nguyên nhân, nói luôn có bật lại được không. *Phán đoán của AI sai* thì khoá tới khi mở app lại: 3 lượt hỏng liên tiếp; 3 lần bạn hoàn tác mục `AI` trong 10 phút (tính ở mọi chế độ: bấm BYPASS hay `GỢI Ý` trước khi hoàn tác không né được). *Hoàn cảnh đổi* thì chỉ hạ, **bạn bật lại được** (qua bước xác nhận) khi điều kiện đã đủ, và không có gì tự bật lại: máy rời AUTO hoặc lane M đo; mất khoá / tắt đồng ý / đổi nhà cung cấp, model hoặc địa chỉ máy chủ (đổi sang cấu hình khác dùng được cũng phải xác nhận lại); khởi động lại thiết bị, nạp preset, CLEAR ALL. Công tắc dùng chung nên mạng nơ-ron (nếu có model đủ quyền) cũng mất `TỰ LÁI` cùng lúc; model đi kèm không có quyền đó nên không đổi; nếu sau này nạp model có quyền đó, câu giải thích `TỰ LÁI` và bước xác nhận sẽ thêm một câu nói mạng cũng có thể đào sâu bậc đầu của notch mới (hiện chữ `N` ở cột `BY`, không nằm trong `ĐÃ ÁP DỤNG`, không hoàn tác ở đó). Ở chế độ `ĐƠN GIẢN` chỉ có một nhãn chỉ-đọc `AI TỰ LÁI` khi nó thật sự đang tự lái. **Chưa có lượt gọi nhà cung cấp thật nào được kiểm.**

**`GỢI Ý` gọi AI khi nào.** Không theo đồng hồ mà theo sự kiện: một tần số vừa bị đặt notch lần thứ ba trong
10 phút, một notch nằm ở trần độ sâu từ 30 giây, hoặc 10 phút đã trôi qua và bảng notch có thay đổi. Cách
nhau ít nhất 2 phút (lượt đầu cũng chờ 2 phút sau khi mở app), **tối đa 12 lượt mỗi giờ và 40 lượt mỗi lần
mở app**; giới hạn theo giờ được ghi lại nên đóng mở app không làm nó đầy lại. Mỗi lượt chạy tối đa 90 giây
và tốn token của khoá bạn đã lưu (chưa đo được chi phí thật: chưa có lượt gọi nhà cung cấp thật nào được
kiểm). Ba lượt hỏng liên tiếp thì AI tự tạm dừng, tới khi bạn đổi nấc công tắc. Không gọi khi đang BYPASS,
đang SOUNDCHECK, chưa đồng ý gửi dữ liệu, hoặc chưa có khoá; **tắt công tắc đồng ý hay xoá khoá thì lượt đang
chạy bị huỷ ngay và các đề xuất đang hiện bị gỡ hết**. Dòng trạng thái ở đầu bảng cho biết AI đang xét, vừa hỏng hay đang tạm dừng; AI hỏng kiểu
gì thì detector vẫn chạy y như cũ. Các giới hạn này chưa chỉnh được trong app.

**Đề xuất trông thế nào.** AI chỉ được chọn trong bốn loại, không viết lời tự do: đào sâu một notch có sẵn
(đúng một bậc kế tiếp của thang −6 / −12 / −18 / −24 dB, trong trần), giữ một notch lâu hơn, nhả một notch nó
cho là nhầm, hoặc không làm gì. Mỗi đề xuất hiện thành một dòng dưới nhãn `ĐỀ XUẤT` và một **dấu rỗng** trên
biểu đồ (vòng và vạch chỉ có viền, cờ `+A` cạnh marker). AI chỉ đề xuất cho notch do detector đặt. Đề xuất
tự biến mất khi không còn đúng nữa: notch đã đổi, hoặc — với đề xuất nhả — slot đó bắt đầu có nguy cơ hú
(`RING RISK` trên mức thấp nhất). Đề xuất nhả không bao giờ hiện cạnh một slot đang rung.

**Ai đã làm gì với notch này.** Bảng `ACTIVE NOTCHES` có cột `BY`: `D` detector, `H` người, `N` mạng nơ-ron,
`A` AI (LLM); `D>A` nghĩa là detector đặt, AI chỉnh sau. Trên biểu đồ, notch do AI hoặc mạng nơ-ron chỉnh có
thêm chữ `A` / `N` trên cờ và một ô vuông nhỏ ở đỉnh nêm. Sau một cú `ÁP DỤNG` notch hiện `D>A`; sau
`HOÀN TÁC` nó hiện `D>H` (hoàn tác là thao tác của người) và mất ô vuông. `H` gồm cả notch đến từ preset và từ `ÁP DỤNG` của soundcheck (đều do người khởi động), và
lần xoá do nạp preset hay restart thiết bị cũng ghi là `human`. File log ghi tác giả cho từng thao tác
(`author`).

## Freeware

Theo quyết định chủ sở hữu **D-07** (23/08/2026): bản phát hành đầu là
**freeware**, không kích hoạt license. Phần mã license vẫn nằm trong source
(đã test đầy đủ 45 test) nhưng cố tình chưa được nối vào app — sẽ bật lại khi
có thông báo. Xem `.superpowers/sdd/2026-08-19-az-soundtech-hands-free/owner-decisions.md`.

## Muốn hiểu bên trong?

Xem [`docs/KY-THUAT-CHONG-HU.md`](KY-THUAT-CHONG-HU.md) — mô tả kỹ thuật đầy
đủ kèm sơ đồ: đường tín hiệu, thuật toán chấm điểm peakiness, mô hình
detector-so-author, và mọi biện pháp an toàn.
