# Kỹ thuật chống hú — AZ Soundtech Hands-free

> Tài liệu mô tả cách hệ thống loại bỏ acoustic feedback, khớp với code
> đang chạy (`src/`). Phần đầu viết tại 07/09/2026, v1.2.0; §3.7 (lane M, 1.3.0), §3.8
> (lane U, 1.4.0) và các sửa lỗi review 2026-10-20 bổ sung sau. Mốc ban đầu: v1.2.0 (đã hiện thực và qua gate
> ctest, **547/547** tại `63c1759`; **đã đóng gói** 2026-09-07 21:46 qua
> `release-alpha.ps1 -Part minor`, SHA-256 `F701FFFCF563…`, 26 848 726 byte (25,6 MB); 1.2.0 = lane G,
> thang độ sâu + nhả dần; 1.1.3 = lane R, chip RING RISK). Số liệu lấy trực tiếp từ
> header/khối `constexpr` trong source. Đọc kèm [`GIOI-THIEU.md`](GIOI-THIEU.md).

## 1. Kiến trúc tổng thể — hai luồng, một đường lock-free

Nguyên tắc nền tảng của real-time audio: **luồng audio không bao giờ được chờ
ai**. Mọi allocation, mutex hay I/O trên luồng đó là một cơn dropout tiềm ẩn.
Vì thế hệ thống tách làm hai luồng, trao đổi nhau qua hai kênh lock-free
(SPSC — single-producer single-consumer), và mọi thứ còn lại dùng mutex thoải mái:

```mermaid
flowchart LR
    subgraph ASIO["Driver ASIO / Windows Audio"]
        HW["Phần cứng âm thanh"]
    end

    subgraph AUDIOTHREAD["Luồng audio (real-time, KHÔNG alloc / KHÔNG lock)"]
        CB["AudioEngine::audioDeviceIOCallbackWithContext"]
        NC["NotchChain ×2 làn × 8 slot<br/>16 notch biquad / làn"]
        TAP["16 tap ring buffer SPSC<br/>(2 làn × 8 slot)"]
        CQ["8 command queue SPSC<br/>LockFreeRingBuffer&lt;NotchCommand&gt;"]
        DRAIN["drainCommandQueue()<br/>≤ 256 lệnh / callback,<br/>ngân sách chung 8 queue"]
    end

    subgraph DETTHREAD["Luồng detector (nền, ×8 — một thread mỗi slot,<br/>trong đó 2 bộ phân tích chạy lockstep, một bộ mỗi làn)"]
        DET["Detector<br/>FFT 2048 · hop 512 · Hann"]
        PA["PeakinessAnalyzer<br/>chấm điểm annulus ±3..±5"]
        CS["CandidateScorer<br/>peakiness × rise × novelty<br/>+ trừ điểm harmonic"]
        CTRL["NotchController<br/>mô hình notch · outbox retry<br/>thang nhả 30 s + 10 s/bậc"]
        SNAP["Snapshot phổ + notch<br/>(mutex, caller-owned copy)"]
    end

    GUI["GUI (message thread)<br/>ModeRail · StatusBadge · SlotTabs<br/>SlotPanel · TuningPanel · DeviceDrawer<br/>SpectrumView · NotchListPanel<br/>(ModeBar cũ còn sống nhưng HIDDEN)"]

    HW -->|"input theo routing slot"| CB
    CB --> NC
    CB -->|"copy post-notch MỖI LÀN của mỗi slot"| TAP
    TAP -->|"read ≤512 mẫu/lần"| DET
    DET --> PA --> CS --> CTRL
    CTRL -->|"Set/Clear(freq,Q,depth)"| CQ
    CQ --> DRAIN --> NC
    DET -.-> SNAP
    CTRL -.-> SNAP
    SNAP -.-> GUI
    NC -->|"output theo routing slot"| CB --> HW
```

Hai chiều bất đối xứng có chủ đích:

| Chiều | Kênh | Vì sao dạng này |
|---|---|---|
| Audio → Detector | 16 tap ring buffer (SPSC, một cái mỗi **làn** của mỗi slot) | Luồng audio chỉ `write()` và **không bao giờ chờ**; ring đầy thì drop và đếm (`getTapDropCount()`) |
| Detector → Audio | 8 command queue (SPSC, một cái mỗi slot) | Luồng audio rút tối đa `kMaxCommandsPerCallback = 256` lệnh mỗi callback — **một ngân sách dùng chung** cho cả 8 queue, không phải 256 mỗi queue; không rút hết cũng chẳng sao — lệnh còn lại chờ kỳ sau |

Mọi dữ liệu GUI cần (phổ, trạng thái notch) đi qua **snapshot có mutex**: luồng
detector không real-time nên chờ được; caller nhận bản copy của riêng mình nên
không có race.

## 2. Đường tín hiệu audio (chu kỳ vài ms)

1. Driver đưa một block vào callback; mỗi slot bật lấy đúng kênh vào/ra nó
   được route.
2. **Bypass mode**: chuyển thẳng in → out (CỘNG DỒN vào ngõ ra, nên nhiều làn cùng ngõ ra vẫn cộng lại như Auto). **Auto/Soundcheck**: mỗi mẫu đi qua
   chuỗi 16 biquad notch của làn nó trong slot.
3. Sau khi xử lý, **mỗi làn sau notch của MỖI slot** được copy một lần vào
   tap ring riêng của làn đó (8 slot × 2 làn = 16 ring) — ở mọi mode, kể cả
   Bypass — detector nghe đúng thứ người nghe được, kể cả khi notch đã cắt.
   Slot mono chỉ ghi làn 0; làn 1 của nó không có ai đọc.
   Tap của mỗi làn lấy đúng tín hiệu sau notch CỦA LÀN ĐÓ (scratch riêng, đã kẹp
   hữu hạn và ±1.0 như ngõ ra), không phải kênh ra chung: nhiều làn cùng một ngõ ra
   vẫn cộng lại ở ngõ ra (đổi mức 0 dB), nhưng detector của slot này không còn
   nghe tiếng hú của slot kia. Block lớn hơn scratch thì tap lấy kênh ra như cũ và
   `getTapScratchFallbackCount()` tăng.
4. Rút command queue (tối đa 256 lệnh, ngân sách dùng chung cho cả 8 queue)
   áp dụng `Set`/`Clear` vào NotchChain.
5. Trả output cho driver. Toàn bộ bước trên: **zero allocation, zero lock**.
   `ScopedNoDenormals` bật ở đầu callback — sau ~4 giây im lặng tuyệt đối,
   chuỗi biquad không có nó sẽ rơi vào limit-cycle denormal và CPU vọt từ
   1.7 ms/s lên 94 ms/s (đã đo, xem ledger CRITICAL 1).

### Bộ lọc notch và độ sâu

Không phải "notch vô hạn" mà là **RBJ peaking-EQ với gain âm**, nên độ sâu là
tham số thật: tại chính tâm tần số, `|H| = 10^(depthDB/20)` theo cấu trúc —
−12 dB nghĩa là còn đúng 0.251 lần biên độ. Ba lớp phòng thủ:

- **Q của mọi lệnh `Set` bị kẹp vào [8, 50]** (`NotchController::kMinNotchQ/kMaxNotchQ`),
  với mọi Origin, kể cả preset (review 2026-10-20, M1). Trước đó chỉ Q ≤ 0 bị từ
  chối, nên một preset sửa tay có Q 0,01 cắt −24 dB một dải rộng nhiều octave.
- `depthDB > 0` bị **từ chối ở cả 3 tầng** (PresetManager → NotchChain → Biquad):
  dạng peaking là đối xứng, gain dương sẽ **khuếch đại đúng tần số đang hú** —
  biến phần mềm chống hú thành máy phát hú.
- Tham số không hợp lệ (Q ≤ 0, freq ≥ Nyquist...) bị chặn trước khi chạm hệ số;
  pole ngoài vòng tròn đơn vị đã được đo bùng tới 3.7e77 chỉ sau 208 mẫu.
- Detector đi theo sample rate của device: `MainComponent` gọi
  `NotchController::setSampleRate` sau mỗi lần start/restart (sửa 2026-10-20, review B1;
  trước đó detector cứng 48 kHz nên ở 44,1/96 kHz notch tự động đặt lệch tần số hú).
- Đổi sample rate khiến notch vượt Nyquist mới → notch về trạng thái Idle giữ
  nguyên tham số (**D-00**: hủy kích hoạt, không clamp, không xóa). Clamp là thứ
  từng tạo đỉnh đầu ra 4.11e18.

**Đổi độ sâu trên notch đang chạy (1.2.0).** `Biquad::setNotchFilter` gọi
`reset()` mỗi lần đổi hệ số, đúng khi tần số hoặc Q đổi và **sai** khi chỉ độ
sâu đổi: xóa `z1/z2` giữa dòng tín hiệu là một bước nhảy vào loa.
`Biquad::rampNotchDepth` giữ nguyên state và nội suy tuyến tính 5 hệ số trong
`NotchChain::kRampMs` = **10 ms cho mọi lần đổi depth**: một bậc 6 dB tương
đương 0,6 dB/ms, nhưng **kẹp lại** (`max(deepestDb, ceiling)` từ một bậc vừa
nhả) hoặc **hạ trần** có thể đi hơn một bậc trong cùng 10 ms — **chủ ý**,
`NotchChain` không ép giới hạn 0,6 dB/ms này (bước nhiều bậc theo hướng sâu
là việc controller phải tự tránh, không phải việc của ramp). `NotchChain::setNotch`
chỉ đi đường ramp khi slot đang Active **và** `freq`, `Q` bằng đúng giá trị đã
lưu; mọi trường hợp khác vẫn reset như cũ.

Vì sao bộ hệ số nội suy an toàn: cố định `freq/Q/sr`, mọi tổ hợp lồi của các bộ
peaking đã chuẩn hóa vẫn **là** một peaking RBJ với gain tử `A_n ≤ 1 ≤ 1/A_d`,
nên `|H| ≤ 1` ở **mọi** tần số — ramp không thể khuếch đại gì, kể cả tần số nó
đang nhắm — và bán kính cực `sqrt((1 − α/A_d)/(1 + α/A_d)) < 1` nên không phân
kỳ. Đo 06/09/2026: gain lớn nhất 1,9e-15 dB trên 3 sample rate × 5 tần số × 3 Q
× 7 cặp độ sâu × 101 điểm, và 20 000 tổ hợp lồi ngẫu nhiên × 400 tần số (ramp
khởi từ một biquad identity chưa cấu hình: −3,5e-11 dB, vẫn không khuếch đại).
Test `Biquad.RampMidpointsNeverBoostAnyFrequency` chốt điều này bằng cách đọc
hệ số **đang chạy** giữa ramp rồi tính `|H|` giải tích.

Suy giảm đo được tại f0 sau khi ramp xong, từng bậc, sai số ±0,5 dB — test
`NotchChain.MeasuredAttenuationMatchesEveryLadderRungWithinHalfADecibel` in ra
`−6,000000 / −12,000000 / −18,000000 / −24,000000 dB` (chạy lại 07/09/2026
trên binary Release ở `fba2626`). Con số đo được không phụ thuộc commit nào
trong lane G: `Biquad` và `NotchChain` **không đổi kể từ `cf023eb`** (và
`cf023eb` chỉ sửa một comment trong `NotchChain.h`), nên mọi binary từ đó tới
nay cho cùng bốn số này.

**Khoảng trống (đã đóng 2026-10-21):** `AudioEngine.cpp` từng `reset()` chuỗi
filter mỗi khi output non-finite (NaN self-heal), **hủy mọi ramp đang bay** và
không replay hệ số, nên filter đứng lại ở độ sâu trung gian trong khi
`NotchInfo.depthDB` đã đọc giá trị đích. Giờ self-heal gọi
`NotchChain::healState()`: xóa state rồi áp lại thiết kế đích đã lưu của mọi
notch Active, nên heal luôn đáp ở độ sâu đích.

## 3. Phát hiện hú — từ mẫu đến điểm số

```mermaid
sequenceDiagram
    participant T as Tap (audio)
    participant D as Detector
    participant P as PeakinessAnalyzer
    participant S as CandidateScorer
    participant C as NotchController
    participant Q as Command queue

    loop Mỗi ~10.7 ms @48 kHz (hop 512)
        T->>D: read ≤ 512 mẫu mới
        D->>D: trượt cửa sổ 2048 mẫu (75% overlap)
        D->>D: Hann window → FFT forward → 1025 magnitudes
        D->>P: phổ hiện tại
        P-->>S: peakiness mỗi bin
        S-->>C: candidates đã chấm điểm
        C->>Q: NotchCommand::Set (freq, Q, depthDB)
        Note over Q: audio thread rút ở callback kế tiếp
    end
```

### 3.1 Cửa sổ FFT

- **2048 điểm, hop 512 → overlap 75%**: một tần số không thể "lọt khe" giữa hai
  lần phân tích. FFT được nới 1024 → 2048 (brief 2026-08-24) để **bin hẹp một
  nửa** — kéo điểm mù tần số thấp từ ~234 Hz xuống ~117 Hz @ 48 kHz. Giá phải
  trả: thêm ~21 ms độ trễ phân tích và ~2× CPU, nhưng **chỉ trên luồng
  detector** — hop không đổi nên nhịp phân tích vẫn ~10.7 ms/spectrum, và luồng
  audio không tốn thêm gì.
- **Cửa sổ Hann**: giảm leakage để một gai hú thật sự là một gai. (Hamming/
  Blackman đều fail test phân biệt — đã kiểm chứng bằng test.)
- **Đồng hồ hai lớp (D-06)**: đồng hồ wall-clock đo thời lượng; cờ
  "tap còn sống" (có mẫu mới trong 250 ms) quyết định khoảng thời gian đó
  **có được tính không**. Mất mic giữa show thì timer đóng băng — không tự nhả
  notch oan, nhưng cũng không đếm "30 giây im" trên audio đã chết. Đồng hồ naive
  "chỉ tăng khi có data" sai vì ~nửa các poll khỏe mạnh là rỗng (5 ms poll vs
  10.67 ms hop).

### 3.2 PeakinessAnalyzer — annulus, không phải lân cận đặc

Một tiếng hú là **một bin nhô cao đứng giữa những bin thấp**. Điểm peakiness:

```
peakiness(bin) = mag[bin] / mean(mag[bin−5 .. bin−3] ∪ mag[bin+3 .. bin+5])
```

Điểm mấu chốt là **vành khuyên (annulus) ±3..±5, loại trừ ±0..±2**:

```mermaid
flowchart LR
    subgraph VÙNG_XUNG_QUANH["Láng giềng của một bin"]
        A["−5 −4 −3"] --- HOLE["⌀ −2 −1 [BIN] +1 +2 ⌀"] --- B["+3 +4 +5"]
    end
    HOLE -.->|"cửa sổ Hann rộng 4 bins:<br/>±1 còn chứa ~50% năng lượng đỉnh.<br/>Tính với ±2 là so tần với CHÍNH NÓ,<br/>trần điểm 4.0 — ngưỡng 10 không bao giờ đạt"| NOTE["Vì sao phải annulus"]
```

Lịch sử thật của con số này: spec gốc viết láng giềng ±2 — đo thử, tiếng ồn
trắng đạt tới **3.46** trong khi tone 1 kHz chỉ **3.29**: nhiễu điểm cao hơn
tín hiệu, ngưỡng 10 không bao giờ bắn. Đổi sang annulus ±3..±5: tone 1 kHz =
**131.7**, tệ nhất nhiễu qua 60 seed = **7.35**, zero báo nhầm. Ngưỡng **10.0**
không đổi — cái sai là bán kính, không phải hằng số.

Hệ quả: bin thấp nhất chấm điểm được là bin 5 (cần 5 bin headroom mỗi bên) —
công thức 5 × sample rate / 2048, tức ~**117 Hz @ 48 kHz** (~107 Hz @ 44.1 kHz,
~234 Hz @ 96 kHz) kể từ khi FFT nới lên 2048 điểm (`PeakinessAnalyzer.h` đánh
dấu đây là "FORMER v1 LIMITATION, FIXED 2026-08-24"). Dưới ngưỡng đó detector
mù. **Caveat**: sweep đo trên đây làm với hình học 1024 điểm — ngưỡng 10.0
**chưa được đo lại** với FFT 2048; nó runtime-tunable trong [5, 20], và cần một
lượt calibration thực địa trước khi tin default này.

**Tần số đặt notch: ước lượng dưới-bin (P1, 2026-10-20).** Một bin ở 48 kHz rộng
23,4 Hz, nên đặt notch ở tâm bin có thể lệch tới nửa bin (11,7 Hz) so với tần số hú.
Notch Q 30, −18 dB đặt lệch như vậy chỉ cắt được **−1,4 dB ở 150 Hz, −3,9 dB ở 300 Hz,
−8,0 dB ở 600 Hz** tại đúng tần số hú, và thang lane G phải đào sâu hơn mức cần.

`PeakinessAnalyzer::subBinOffset` dựng một parabol qua log-biên độ của bin đỉnh và
hai bin kề bên. Cách tính:
- độ lệch δ = ½(a−c)/(a−2b+c), với a, b, c là log-biên độ của bin trái, bin đỉnh,
  bin phải;
- δ bị kẹp vào ±0,45 bin, nên `lround(hz/binWidth)` vẫn trả về đúng bin đã dò.
  Vòng reinforce, bộ nhớ phòng và phép "trong một bin" của soundcheck vì thế không
  đổi;
- δ = 0 khi ba điểm không tạo thành đỉnh: bin ở rìa, đỉnh phẳng, biên độ 0 hoặc
  không hữu hạn.

Kết quả đo với tone thật qua Detector (Hann, FFT 2048), vị trí tone từ −0,4 tới +0,4
bin: sai số **≤ 0,016 bin (≈ 0,4 Hz)** từ 155 Hz tới 4,7 kHz. Một notch Q 30, −18 dB
đặt theo ước lượng cắt **−18,0 dB** tại tone 315 Hz; đặt ở tâm bin chỉ cắt −4,5 dB
(`tests/test_peakiness.cpp`, `PeakinessSubBin.*`).

### 3.3 CandidateScorer — không phải mọi gai đều đáng khóa

Peakiness chỉ là một nhân tử. Điểm cuối = **peakiness × rise × novelty**, kèm
**phạt harmonic**: nếu tần số F nằm trong dải bội 1.4×–4.1× của một notch đã
khóa thì điểm nhân thêm 0.5. Không có chỗ cho việc cắt bội số của nốt nhạc —
harmonic của keyboard không phải hú.

Hai tham số thời gian của scorer đều runtime-tunable (brief 2026-08-24):
**rise reference** mặc định 250 ms (chỉnh được 100–1000 ms) — mag hiện tại so
với mag ~250 ms trước; và **persistence** mặc định 3 block liên tiếp (chỉnh
được 1–10) trước khi phát lệnh `Set`. GUI gom chúng vào ONE-KNOB RESPONSE:
SAFE (500 ms/4/trần −12 dB/Q40/thr 12.0), BALANCED (250/3/trần −18/30/10.0), AGGRESSIVE
(100/1/trần −24/20/8.0), tự chuyển CUSTOM khi chỉnh tay; mỗi slot chọn theo tuning
Global chung hoặc Custom riêng.

Ngưỡng peakiness (`thr`) đi tới **cả** analyzer lẫn scorer: cổng của scorer và trục
`pNorm = (p/thr − 1)/9` dùng ngưỡng đang đặt. Trước 2026-10-20 (review I3), scorer
dùng hằng 10, nên mọi ngưỡng dưới 10, kể cả 8.0 của AGGRESSIVE, chạy y như 10.

### 3.4 NotchController — detector là tác giả duy nhất (D-05)

Quyết định kiến trúc quan trọng nhất: **detector là người duy nhất ra lệnh
notch**. Nó không đọc lại trạng thái filter (đọc ngược cross-thread là nơi sinh
race); nó **nhớ những gì mình đã lệnh**. Preset nạp giữa show cũng đi vào qua
detector ("detector nhận nuôi") chứ không ai tự tay đặt vào NotchChain.

Trạng thái mỗi slot mang theo đồng hồ riêng (`locked_at`, `last_detected_at`)
— đây cũng chính là dữ liệu cột "Locked Time" của GUI cần. Lệnh Set/Clear đi
vào outbox có **retry**; audio thread rút ≤ N lệnh/callback nên một đống lệnh
cũng không kéo dài callback.

**Thang độ sâu (1.2.0, lane G).** Depth không còn là một số cố định đọc lúc
đặt. Bậc cố định: `kDepthLadderDb = {−6, −12, −18, −24}`; slider độ sâu của
preset là **trần**, đọc **sống** mỗi tick. **Thang hiệu lực (Q13) = các bậc cố
định NÔNG HƠN trần, cộng chính trần làm bậc cuối**: trần −10 (`presets/Music.json`)
⇒ −6 → −10; trần −13,7 ⇒ −6 → −12 → −13,7; trần −18 ⇒ −6 → −12 → −18; trần −6
⇒ không bao giờ đào. Bậc cuối = trần, có thể là số lẻ — đây là chỗ DUY NHẤT một
notch Detector không đứng trên bậc cố định. Không có bước lượng tử hóa nào:
lượng tử trần −10 xuống −6 sẽ làm Music nông hơn 1.1.3 4 dB mà không ai báo.

- **Đặt**: −6 dB, hoặc −12 nếu `riseRatio ≥ kSteepRiseRatio` = 2.0 (đỉnh lên
  ≥ 6 dB trong cửa sổ rise), rồi kẹp về trần. Notch Soundcheck không có thang
  (KD-7).
- **Đào**: trong vòng reinforce, bin còn vượt ngưỡng peakiness ⇒ sâu thêm một
  bậc mỗi `kDeepenAfterMs` = 300 ms, dừng ở trần (bước cuối có thể NHỎ hơn
  6 dB: trần −10 thì bước cuối là 4 dB). Tiêu chí đào và tiêu chí "còn hú" là
  **cùng một phép thử trên phổ SAU notch**, nên thang dừng ở bậc đầu tiên làm
  bin hết vượt ngưỡng — có thể là −6 hoặc −12 suốt đời notch. Đó là chủ ý (Q7):
  độ sâu theo nhu cầu, không theo mặc định. **Không test nào trong suite chứng
  minh được điều này** (M-3): harness ghi tone THÔ vào `h.tap`
  (`tests/test_notchcontroller.cpp:350-355`) nên analyser không bao giờ thấy
  phổ đã bị notch, và trong test thang luôn leo tới trần. Chỉ dàn thật kiểm
  chứng được — nêu trong tester notes, đừng dựng test giả cho nó.
- **Nhả**: `quietMs` tích lũy khi bin im; ≥ `kReleaseFirstMs` = 30 s ⇒ nông
  một bậc, mỗi `kReleaseStepMs` = 10 s tiếp theo một bậc nữa, tới −6 thì
  `Clear(AutoRelease)` — **30–60 s** tùy bậc đang đứng lúc bin im: 30 s từ −6
  (đã ở bậc nông nhất, hết 30 s là `Clear` luôn, không có bậc nào để nhả),
  40 s từ −12 (và từ −10 của `Music.json`: `nextShallowerRungDb(−10) = −6`),
  50 s từ −18, 60 s từ −24. Đồng hồ
  **đóng băng** khi `frameScoreValid_ && frameMaxScore_ ≥ kRiskFreezeFraction`
  (= 0.55) `× kConfirmScore` (băng RISING của chip), không có trần thời gian
  (Q9), và đóng băng là **theo slot**: một bin đang căng giữ **mọi** notch của
  slot đó ở nguyên bậc. Cờ `SnapshotBuffer::releaseFrozen` publish ra nhưng
  1.2.0 chưa vẽ.
- **Kẹp lại**: bin hú lại khi đang nhả ⇒ về `deepestDb` **ngay trong frame
  đó**, không chờ 300 ms — nhưng **luôn kẹp bởi trần đang có hiệu lực**
  (`max(deepestDb, ceilingDbFor(n))`, M-B). Trần đọc sống, nên nếu người vận
  hành kéo slider nông đi trong lúc notch đang nhả, lần kẹp lại KHÔNG được
  vượt giá trị mới. Song song, `deepestDb` của notch Detector bị kẹp về trần
  mỗi tick, kể cả khi notch đang nông hơn trần — đó là đường duy nhất bắt được
  trường hợp này.
- **Nhớ phòng**: mỗi làn `kMemoryEntriesPerLane` = 16 mục
  `{tần số, deepestDb, thời điểm nhả}`, TTL `kMemoryTtlMs` = 5 phút, khớp
  **đúng cùng bin** (±0 — lệch một bin là 21,5 Hz @44,1k/2048, đủ để một
  partial nhạc cụ bên cạnh kế thừa nhầm một vết cắt sâu). Dùng một lần, và
  theo Q14 **chỉ được đào sâu hơn**, không bao giờ làm một placement nông đi.
  Xóa sạch khi `setWidth` / `clearAll` / `setSampleRate`. Không persist ra đĩa.
- Mọi lần đổi độ sâu đi qua `pushRetuneLocked` — anh em của `pushClearLocked`,
  gọi khi đã cầm `modelMutex_`. Không gọi `setNotch`/`setNotchImpl` từ đó
  được: mutex **không đệ quy**, và `setNotchImpl` sẽ ghi đè `lockedAtMs`, tức
  nhãn tuổi mà lane D ghi vào mọi `notch_clear`.

**Ngoại lệ KD-7**: notch đặt trong Soundcheck (Origin::Soundcheck) **miễn trừ
mọi thứ ở trên** — không thang, không đào, không nhả tự động; chỉ nhả qua
`clearNotch`/`clearAll` tường minh, vì tần số phòng "tự khai" lúc soundcheck là
tần số nguy hiểm cả buổi.

**Theo làn (lane S, 2026-09-05).** Slot stereo có hai bộ phân tích (Detector +
PeakinessAnalyzer + CandidateScorer) chạy lockstep trên cùng một detector
thread, mỗi làn tự đếm persistence và tự đặt notch trên làn của mình (INDEP,
mặc định). LINK trên SlotPanel trả về hành vi cũ: một làn confirm → cả hai làn
nhận notch tại index rảnh ở cả hai làn. Auto-release theo (làn, index); khi
LINK, cặp nhả cùng lúc khi cả hai làn im. Tham số `laneAsymmetryBonus` (mặc
định 1.0, chưa có núm GUI) chờ sweep ở lane T. Ctor một tap (test cũ) luôn LINK.

### 3.5 Chế độ hoạt động

```mermaid
stateDiagram-v2
    [*] --> Bypass
    Bypass --> Soundcheck : nút SOUNDCHECK (15 s)
    Soundcheck --> Auto : người vận hành bấm AUTO
    Bypass --> Auto : nút AUTO
    Auto --> Bypass : nút BYPASS
    Soundcheck --> Bypass : nút BYPASS

    state Bypass {
        note right of Bypass : Chuyển thẳng in→out (cộng dồn).<br/>Tap VẪN chạy — detector vẫn thấy phòng
    }
    state Soundcheck {
        note right of Soundcheck : Khóa mọi đỉnh tìm thấy,<br/>KHÔNG tự nhả (KD-7).<br/>Hết 15 s detector tự NGỪNG DÒ<br/>nhưng mode KHÔNG tự chuyển —<br/>chờ người vận hành bấm AUTO
    }
    state Auto {
        note right of Auto : Đặt nông rồi đào sâu theo nhu cầu,<br/>nhả dần từng bậc khi im
    }
```

Soundcheck dùng cho 15 giây đầu buổi: để phòng "tự khai" — đẩy monitor lên,
bật mic, app khóa sẵn các tần số nguy hiểm trước khi khán giả vào.

### 3.6 Chip RING RISK — số của detector, không phải số thứ hai

Chip **RING RISK** trên thanh analyser (nối data 06/09/2026, lane R) đọc đúng
`score` mà quyết định đặt notch dùng — `breakdown.score × asym`, lấy **max**
trên mọi candidate của mọi làn đang phân tích của slot. GUI **không** tự tính
peakiness: hai con số cùng đo một thứ nhưng khác cửa sổ/khác frame sẽ mâu thuẫn
nhau trên màn hình, và người vận hành không có cách nào biết filter đang nghe
số nào.

**Đường dữ liệu.** Vòng detection gom `frameMaxScore_` / `frameScoreValid_` cho
frame đang xử lý; khối publish nằm **dưới** vòng đó nên score, phổ và danh sách
notch cùng rời ra trong **một** lần khóa `snapshotMutex_`, cùng một khoảnh khắc.
Không thêm lock, không thêm thread. Danh sách notch vẫn được gom **trước** khi
frame được chấm, nên notch mà chính frame này đặt chỉ xuất hiện ở snapshot **kế
tiếp** — đó là điều làm cho chip đỏ **trước** khi dòng notch hiện ra trong ACTIVE
NOTCHES, chứ không phải cùng lúc.

**Cờ valid.** `ringRiskValid` chỉ đúng khi detection đang bật **và** ít nhất một
làn đang chạy đã commit ≥ 1 block lịch sử **kể từ lần reset gần nhất** (start,
đổi device, đổi sample rate, `setWidth`). Sai → chip hiện `N/A`. Số 0 khi không
đo được **không** được vẽ thành "LOW": một chỉ báo trấn an sai còn tệ hơn một
chỉ báo thú nhận là nó không biết.

**Ranh giới đặt lại (A-R4, sửa 09/11/2026, quyết định HW-174.Q3).** Đổi device,
đổi sample rate hay driver tự restart đặt lại **cả 8** slot. Sửa routing của **một**
slot (`changeSlotConfig`) chỉ dừng → áp config → `setSampleRate`/`setWidth` → xả
backlog tap → chạy lại detector **của slot đó**; engine áp cấu hình slot bằng atomic
nên không restart device, không đụng ring của slot khác. Bảy detector còn lại giữ
nguyên luồng, bộ nhớ phòng và lịch sử RING RISK. Soundcheck đo chủ động đang chạy bị
huỷ nếu phép đo đang trỏ vào slot bị sửa hoặc vào kênh vào/ra mới của nó; nếu không
liên quan thì chạy tiếp. Các vòng lặp nạp/khôi phục của lane U ghi `settings.json`
đúng một lần ở cuối.

**Banding (phía GUI).** `score` là tích 0..1, nên ngưỡng là
`CandidateScorer::kConfirmScore` (0.7) và nó được **publish trong snapshot** —
GUI không hardcode con số nào: `!valid → N/A`; `< 0.55 × thr → LOW`;
`< thr → RISING`; `≥ thr → CRITICAL`. Score NaN, hoặc threshold không hữu hạn
hay ≤ 0, cũng cho `N/A` (nếu không, mọi score sẽ đọc thành CRITICAL).

**Chống nháy.** Hold 750 ms: bước LÊN tức thì, bước XUỐNG phải chờ 750 ms kể từ
lần cuối mức đó còn được xác nhận (frame bằng đúng mức đang giữ cũng nạp lại
hold, nếu không chip sẽ chớp xuống một frame mỗi 750 ms khi score nằm ngay mép
band). `Unavailable` thắng hold — detector ngừng chấm thì giữ tiếp một CRITICAL
cũ là bịa dữ liệu.

**Khoảng trống đã biết (chưa vá).** Luật trên chỉ áp dụng khi vẫn còn snapshot
được **publish**: rig dừng/đang restart, hoặc tap còn sống mà không block nào
tới, thì không ai ghi snapshot mới, bản ghi cuối vẫn đọc được và hold nạp lại
trên đúng band cũ — chip có thể nằm CRITICAL trên một PA đang im. Rào chắn
`! engine_.isRunning()` phía provider **không ship được** với fixture headless
hiện tại (không test nào mở device nên cờ đó luôn false, và rào chắn làm hai test
wiring đang xanh đổ đỏ — đo 06/09/2026). Hướng vá đã đặt tên: cổng "cũ quá"
theo `lastDataMs_`/sequence number trong provider, vá được cả hai trường hợp —
chờ chủ sở hữu quyết, xem `docs/spec-ring-risk.md` mục "Known gaps (owner)".

**Mức thay đổi level: 0 dB.** Toàn bộ phần này là readout: không đổi
`NotchCommand`, không đổi hệ số filter, không đổi quyết định đặt/xóa notch.

### 3.7 Soundcheck đo chủ động (1.3.0, lane M) — đo trước khi hú

Tới 1.2.0, "soundcheck" nghĩa là **ngồi nghe 15 giây và chờ phòng tự hú**
(`AudioEngine::Mode::Soundcheck`). Lane M đảo chiều: app **tự sinh tín hiệu và
phát ra PA** để đo loop gain từng bin, rồi **đề xuất** notch phòng ngừa. Đây là
lần đầu tiên app là một **nguồn tín hiệu**, không chỉ là một bộ trừ gain — và
đường ra không có limiter nào, chỉ có kẹp cứng ±1.0f.

#### Bốn điểm chèn trong callback, và tại sao chúng nằm đúng chỗ đó

`AudioEngine::audioDeviceIOCallbackWithContext` nhận thêm bốn chỗ:

1. **Thu mic thô** (`src/app/AudioEngine.cpp:701`): `capSource =
   inputChannelData[scInCh]`, lấy thẳng từ con trỏ vào của callback, **trước mọi
   DSP**.
2. **Tắt làn** (`:769`): `if (scOut >= 0 && outIdx == scOut)` — mọi làn có kênh
   ra trùng kênh đang đo bị bỏ qua, và `chain.clearState()` được gọi mỗi block
   cho làn đó.
3. **Tiêm sweep** (`:852-893`): cộng mẫu sweep vào đúng một kênh, `scOut`.
4. **Ghi ring thu** (`:954-957`): chỉ khi `scCaptureActive` và `capSource` khác
   null.

**Con trỏ thu KHÔNG được lấy bên trong vòng lặp per-lane.** Mic đo, theo định
nghĩa, **không nằm trong bảng định tuyến** — đó chính là nghĩa của "mic thô".
Một điểm thu chỉ nổ khi có một làn **đang bật, định tuyến đúng** đọc từ
`scCaptureInChannel_` sẽ thu **không gì cả** trong trường hợp thường gặp, và
thread lane M sẽ báo mọi kênh là "không đo được" mà không có manh mối nào. Con
trỏ vì thế được **hoist** lên cạnh chỗ kiểm biên.

**Điểm tiêm phải nằm TRÊN kẹp ±1.0f** (`:911-927`, `kMaxOutputLevel` ở `:20`).
Kẹp cuối đường là hàng rào cuối cùng trước driver; sweep đi **qua** nó, không đi
vòng. Sweep đã tự kẹp ở nguồn tại `kSoundcheckMaxPeak = 0.1f` (−20 dBFS) ở
**cả** chỗ đặt **lẫn** chỗ dùng — một giá trị có hai đường trở nên sai thì một
kẹp là nửa cái kẹp (bài học lane G) — nên trên thực tế kẹp ±1.0f không phải làm
việc gì ở đây. Nhưng nó vẫn phải nằm sau, và không được bỏ.

#### Tắt theo KÊNH NGÕ RA, không theo `(slot, làn)`

Callback xoá trắng mọi kênh ra (`:790-800`) đúng để DSP **cộng dồn** `out[n] +=
v` (`:846`). Nhiều slot cộng dồn lên **cùng một** kênh ra. Vì thế tắt một
`(slot, làn)` **không mở được** vòng hú của kênh đó: kênh vẫn mang tiếng mic từ
slot khác, và phép đo sẽ đo cả tiếng mic lẫn sweep. Chỉ có tắt **mọi làn có
`outIdx == scOutChannel_`** mới cho kênh đó mang **duy nhất** sweep.

Tắt bằng `continue` là **đóng băng state DF1 của `NotchChain`** tới 4,5 giây; mở
lại, đáp ứng tự do từ state cũ có thể lớn gấp ~5–6× mức lúc tắt — một tiếng
"cạch" tại tần số notch. Nên mỗi block, làn bị tắt được gọi
`NotchChain::clearState()`: **state-only**, không đụng `rampRemaining_`, vì
`reset()` sẽ làm mắc kẹt mọi ramp độ sâu của lane G đang bay.

#### Tám atomic, đọc MỘT LẦN, cạnh `bypass`

`AudioEngine` nhận **tám atomic soundcheck**, một bộ đếm và một ring. Cả tám
được snapshot **một lần** ở đầu callback (`:664-680`), cạnh `bypass` và
`currentSampleRate_`, và phần còn lại của callback chỉ dùng bản sao stack — luật
nhà, đúng như mọi state cross-thread khác. Đọc lại giữa chừng là cho phép sweep
được sinh với một `T` và đánh chỉ số bằng một `T` khác.

| Atomic | Giữ gì |
|---|---|
| `scOutChannel_` | kênh ngõ ra đang đo; `-1` = nghỉ. Publish **release**, đọc **acquire** |
| `scSuspendTaps_` | treo ghi tap, giữ SUỐT lần chạy |
| `scCaptureInChannel_` | kênh mic đo |
| `scCaptureActive_` | giấy phép thu, **tách khỏi** `scOutChannel_` |
| `scSampleIndex_` | chỉ số mẫu của sweep; **âm** = đang chạy đà im lặng |
| `scPeak_` | đỉnh đã kẹp |
| `scRampOutAtSample_` | mỏ neo ramp tắt, callback **tự chốt** |
| `scRampOutRequested_` | message thread **xin** tắt; callback chốt mỏ neo ở block đầu tiên thấy cờ |

Cặp `scRampOutRequested_` → `scRampOutAtSample_` tồn tại vì hai lý do, và cả hai
là lỗi thật đã bắt được: (a) chốt mỏ neo trên message thread làm block ramp đầu
tiên bắt đầu ở envelope 0 — tức **cắt phựt** — khi buffer ≥ 1440; (b) một abort
kiểu `device_changed` để lại mỏ neo cũ không ai xoá, treo controller ở "chờ về
−1" và **cắt cụt lần chạy sau**. `setSoundcheckOutputChannel()` xoá cả hai trước
khi publish kênh mới, và `setSoundcheckOutputChannel(-1)` là **chốt chặn abort**
cuối cùng.

Kiểm biên là **mỗi callback**, với số kênh của **chính callback đó**
(`:686-689`) — một lần restart device xuống ít kênh hơn mà không có nó là một
lần ghi ngoài mảng trên audio thread.

#### Treo tap khoá theo `scSuspendTaps_`, không theo `scOutChannel_`

`scOutChannel_` **về −1 ở mỗi `Gap`**. Khoá việc treo ghi tap theo nó thì tap
bật lại **300 ms một lần** ⇒ ≈ 0,72 s mỗi kênh ⇒ **≈ 11,5 giây cho 16 kênh** —
vượt `kReleaseStepMs` (10 s), đủ để thang nhả của lane G bước một bậc giữa lúc
đang đo. `scSuspendTaps_` giữ nguyên từ `Arm` tới hết đuôi của kênh **cuối
cùng**, nên tổng phần `liveMs_` trôi vì một lần chạy là **≤ ~420 ms cho cả lần
chạy**, không phải cho mỗi kênh, và `tapDropCounts_` **không tăng**.

Hệ quả dây chuyền: `copySnapshot()` được làm mới **bên trong vòng drain**
(`src/app/NotchController.cpp:568-582`, `:617-650`), nên treo tap là **đông cứng
snapshot**. Overlay lúc đang đo vì thế vẽ dữ liệu của **chính lane M**, và mọi
lần đọc `index` chỉ xảy ra sau khi tap đã chạy lại.

#### Toán của phép đo

Ba luồng mẫu vào: nền nhiễu, sweep tham chiếu **tái sinh** từ
`SoundcheckSignal`, và cái mic thật sự nghe. Cùng biến đổi với detector — FFT
2048 điểm, hop 512, cửa sổ Hann — nên một chỉ số bin nghĩa **cùng một tần số** ở
hai nơi, và một đề xuất của soundcheck rơi đúng bin mà detector sống sẽ nhìn.

```
Nbar[k] = (Σ trên khung nền |mic_f[k]|²) / frames_N
EX[k]   =  Σ trên khung tham chiếu |X_f[k]|²
EY[k]   =  Σ trên khung thu       |Y_f[k]|²
H_dB[k] = 10·log10( max(EY[k] − Nbar[k]·frames_Y, ε) / max(EX[k], ε) )
```

`X` là dBFS ở **ngõ ra** của app, `Y` là dBFS ở **ngõ vào**, nên `H` là hàm
truyền của **toàn bộ phần vật lý** của vòng. Vòng khép lại qua app, và app là
unity ở mọi tần số khi không có notch. Vậy:

> **Hú xảy ra ở bin nào có `H_dB[k] ≥ 0`, và biên của bin đó là
> `margin = −H_dB[k]` dB.** Đây là con số app vẽ lên phổ.

**Vì sao không bù trễ, và lập luận đó ngừng đúng ở đâu.** Đây là một **tỉ số
NĂNG LƯỢNG theo bin**, không phải một phép tương quan theo thời gian: năng lượng
sweep bơm vào bin `k` không phụ thuộc vào lúc nó tới, và năng lượng mic nhận ở
bin `k` cũng vậy — **với điều kiện** cửa sổ thu chứa cả phần quét lẫn phần ngân.
Điều kiện đó là toàn bộ rủi ro. Một cộng hưởng ngân dài hơn cửa sổ thu bị **đọc
thiếu** đúng bằng phần năng lượng rơi ra ngoài, và không gì ở đây sửa nó: sai số
đó được **đo** bởi `DecayLongerThanTheTailIsUnderRead`
(`tests/test_loopgainestimator.cpp`) chứ không bị giấu. **Đọc thiếu là hướng an
toàn** — nó đề xuất cắt ít hơn nhu cầu thật, không bao giờ nhiều hơn.

**Băng tin cậy hẹp hơn băng quét.** Một sweep log biên độ hằng dành **thời gian
bằng nhau cho mỗi octave**, nên năng lượng **trên mỗi Hz** giảm theo `1/f`: với
bin cố định 23,4 Hz, một bin ở 10 kHz nhận **đúng 20 dB ít hơn** một bin ở
100 Hz. Vì thế v1 **quét** 100 Hz – 10 kHz nhưng chỉ đánh dấu tin cậy trong
`[kSweepLowHz, kTrustedHighHz] = [100 Hz, 6 kHz]`. Bin trên 6 kHz vẫn mang giá
trị `H_dB` — chúng **được vẽ** — và **không bao giờ được đề xuất**. Pre-emphasis
(+3 dB/octave) hoãn: nghiêng phổ của sweep là đổi thứ phát ra PA, tức một quyết
định mức riêng, và chưa có dữ liệu rig nào để chọn độ nghiêng.

Hai cổng SNR **tách rời**: SNR cả băng `< 12 dB` ⇒ **không bin nào** được tin
(kênh trả về "không đo được"); SNR từng bin `< 6 dB` ⇒ riêng bin đó không được
tin.

#### Từ `H_dB` ra độ sâu đề xuất

Một bin được **đánh dấu** khi `H_dB ≥ −6 dB` (`kCandidateMarginDb`) và nó nhô
lên ít nhất **6 dB** trên trung bình 1/3-octave quanh nó (`kMinProminenceDb`).
Độ sâu thô là lượng cắt để còn lại **6 dB** biên (`kTargetMarginDb`); dưới
**3 dB** (`kMinUsefulCutDb`) thì không đề xuất. Rồi lượng tử:

> **Lấy bậc NÔNG NHẤT sâu ít nhất bằng `depth_raw`**, trong thang
> `−6 / −12 / −18 / −24`, bão hoà ở `kMaxDepthDb`; **trần preset được áp bằng
> `max(rung, ceiling)`**, và **trần chính là bậc cuối** — nên nó **không nhất
> thiết rơi đúng bội số của 6 (`presets/Music.json` mang −10)**.

Phát biểu ngược ("bậc sâu nhất không sâu hơn `depth_raw`") cho −6 khi cần −8 và
**tập rỗng** khi cần −5; sáu ví dụ tính lại bằng tay là thứ bắt được nó.

Trần "chưa đặt" mang sentinel **`NaN`** (`SoundcheckCandidates::Input::ceilingDb`
mặc định `quiet_NaN()`) — 0.0 là hướng an toàn nhưng không phân biệt được với
"phòng sạch". Bẫy: `std::max(rung, NaN)` **trả về `rung`**, nên sentinel phải
được kiểm bằng `std::isfinite` **tại cửa**, và `Output::ceilingMissing` phải
được phơi ra GUI thành một câu riêng.

Tối đa **6 bin mỗi làn** (`kMaxPreventivePerLane`). Không đặt lên bin đã có notch
sống trong **±1 bin**, kể cả notch vừa do chính lượt `ÁP DỤNG` này đặt. Và độ
sâu thật đặt xuống là `max(đề xuất, slider DEPTH đang để)` — **cái kẹp cuối
trước PA**, đọc ở cả hai chỗ gọi `setNotch` (bài học lane G M-B).

#### Phạm vi dọn: sổ per-slot, không phải một `Origin` mới

Mode `SOUNDCHECK` 15 giây thụ động **cũng** sinh notch mang `Origin::Soundcheck`
(`src/app/NotchController.cpp`, `placeConfirmed`). Một lượt `ÁP DỤNG` dọn "mọi
notch origin Soundcheck" sẽ **xoá im lặng** lớp bảo vệ người vận hành đã tự khoá
vào. Vì thế phạm vi dọn là một **sổ `(làn, index, Hz)` mỗi slot** do caller giữ
(`SoundcheckApplyLedger`, một cái cho mỗi slot, sống suốt đời `MainComponent`),
khớp theo `active && origin == Soundcheck && |Δhz| ≤ 1 bin`. Notch của mode cũ
**không bị đụng**.

Giá phải trả, đã ghi trong header: một mục sổ bị mồ côi bởi `CLEAR ALL` hoặc một
lần đổi width được mang theo vô hạn (chặn trên bởi `kTotalSlots`), và về lý
thuyết có thể quy một notch origin-Soundcheck tương lai ở cùng `(làn, index)`
trong ±1 bin về sổ này. `CLEAR ALL` **không** reset sổ.

#### Lane M không ghi và không tiêu "phòng nhớ" của lane G

Đúng hai dòng giữ điều đó, và **cả hai nằm trong `placeConfirmed`** — đó là lý
do test phủ chúng phải lái một lần đặt của **detector thật**, không phải gọi
`setNotch`:

- `src/app/NotchController.cpp:1117` — chặn một lần đặt Soundcheck **TIÊU** một
  mục phòng nhớ;
- `src/app/NotchController.cpp:1170` — chặn một độ sâu đã nhớ **QUYẾT ĐỊNH** độ
  sâu của một lần đặt Soundcheck.

#### Bộ tự hủy, bộ từ chối, và cổng nền

**Từ chối chạy** (`Refusal`, trả về từ `arm()`, không phải `bool` — một cú từ
chối phải nói được lý do): engine chưa `isRunning()`; device không có kênh; slot
đang tắt; cặp kênh vào/ra không hợp lệ với số kênh **thật**; **`RING RISK` ở băng
`RISING` trở lên**, viết ra thành danh tính `ringRiskValid && ringRiskScore >=
kRiskFreezeFraction × ringRiskThreshold` = 0,55 × 0,7 = **0,385** (lấy tích từ
snapshot, không chép hằng 0,385) — `ringRiskValid == false` **KHÔNG** từ chối;
tham số không hợp lệ (trần không hữu hạn, sample rate 0); đang chạy rồi; đang có
ramp tắt chưa xong. Ring-risk được kiểm lại **tại `Arm`**, với cùng một danh
tính như lúc preflight, vì hộp thoại xác nhận có thể đã mở hàng chục giây.

**Cổng ring-risk đọc snapshot XẤU NHẤT của cả dàn, không phải slot đang hiện**
(final review I-2, 15/09/2026). Cả hai cổng — preflight và `Arm` — trước đây chỉ
đọc `notchControllers_[displayedSlot_]`, đúng cùng nguồn với chip trên thanh
analyser. Nhưng chip trả lời câu "slot tôi đang theo dõi đang thế nào", còn cổng
này trả lời câu **"có an toàn để làm một kênh ngõ ra im và làm mọi detector mù
trong 72 giây không"**: `arm()` tắt detection trên **mọi** slot và
`buildSoundcheckTargets()` quét **mọi** slot đang bật, nên một phòng đang ngân ở
slot 1 trong khi console xem slot 0 vẫn được quét bình thường — với đúng cái
detector lẽ ra bắt được nó vừa bị tắt.

`MainComponent::worstRingRiskSnapshot()` duyệt **mọi slot đang bật, cộng slot
đang hiện** (giữ slot đang hiện trong tập để hành vi cũ là tập con: cổng chỉ
chặt thêm, không bao giờ lỏng ra — luật chung số 10), **bỏ qua** slot có
`ringRiskValid == false` (detector chưa chấm frame nào publish score 0.0f, để nó
thắng một phép `max` là giấu mất số thật), và lấy `ringRiskScore` cao nhất. Slot
mà con số ấy đến từ được ghi vào `soundcheck_start` thành **`ring_risk_slot`**
(`null` khi chưa slot nào chấm được frame nào): `ring_risk` đứng một mình không
còn nói được nó đang tả chuỗi nào.

**Chín lý do tự hủy** (`AbortReason`, tên trong log): `user_stop`, `esc`,
`engine_stopped`, `device_error`, `device_changed`, `mic_hot`, `room_ringing`,
`capture_drop`, `noise_floor_unmeasured`. Mỗi lý do trừ hai lý do do ngón tay
gây ra có **một câu riêng** trên màn hình: mọi abort khác được quyết trên thread
lane M, thứ **không được phép đụng một component nào**, nên câu đó là chỗ **duy
nhất** người vận hành từng được biết vì sao một lần chạy biến mất.

**Cổng nền** so độ nhọn phổ của cửa sổ nền 0,5 s với **`getPeakinessThreshold()`
đang sống của detector** (mặc định 10,0), đọc **một lần trên message thread lúc
`Arm`** và trao vào qua `RunParams::noiseFloorGate` — thread lane M **không bao
giờ cầm con trỏ tới `NotchController`**. Cổng chạy trong băng
`[kSweepLowHz, kTrustedHighHz]`, giống detector, để một tiếng rít 15 kHz của đèn
LED hay tiếng ù nguồn không hủy lần chạy. Không chấm được khung nào thì cổng
**hỏng theo hướng ĐÓNG**: dừng với `noise_floor_unmeasured`, không đoán là phòng
sạch.

> **Đơn vị.** `peakinessAt` là một **tỉ số không chặn trên** (nhiễu đo được
> ~7,35; tone 1 kHz ~131,70). `CandidateScorer::kConfirmScore = 0.7f` là ngưỡng
> của một **tích 0..1**. So hai thứ đó với nhau — như spec rev 2 từng viết —
> **hủy mọi lần chạy ở mọi phòng**. Lane R đã sai đúng kiểu này ở chiều ngược
> lại ba tuần trước đó. **Nêu đơn vị của cả hai vế, trong comment, ngay tại chỗ
> so sánh.**

**Kênh ngõ ra chỉ được arm SAU khi cổng nền nói phòng đã yên.** Trong pha nền,
`scOutChannel_` vẫn là −1 — không có đồng hồ audio nào đang chạy về 0 để một lần
poll trễ đua với. Gate qua rồi thì `scSampleIndex_` được publish ở
**`−kSweepLeadInMs` = −20 ms** và **sau đó** kênh mới được arm, nên mẫu phát đầu
tiên luôn là index 0, đúng đầu ramp raised-cosine, với **mọi** buffer size. Giá:
0,5 s im khai báo thành **0,52 s**, tức **4,52 s mỗi kênh** thay vì 4,5 s
(+0,3 s cho 16 kênh). Mọi deadline sau đó được **đóng dấu lại từ lần poll của
cổng**, không cộng dồn từ deadline của pha nền — nếu không, một lần poll trễ `L`
sẽ rút ngắn đuôi đi `L`, và với `L > 700 ms` sẽ **nhả một kênh chưa im**, tức
một cú cắt phựt.

**Độ trễ dừng xấu nhất** (từ lúc bấm `DỪNG` tới lúc biên độ sweep bằng 0, phía
app):

| Thành phần | @ buffer 64 / 48 kHz | @ buffer 1024 / 48 kHz |
|---|---|---|
| Chờ callback kế đọc cờ | ≤ 1,3 ms | ≤ 21,3 ms |
| Ramp-out raised-cosine | 30 ms | 30 ms |
| **Tổng phía app** | **≤ 31,3 ms** | **≤ 51,3 ms** |

Cộng độ trễ ra của driver và amp, thứ app không điều khiển được. **Không có
đường nào cắt phựt**: ramp do **chính callback** sinh, nên nó chạy xong kể cả khi
thread lane M đã chết.

#### Khoá console ba mức, và báo cáo giữ màn hình tới khi bấm `BỎ`

`SoundcheckLock` có ba giá trị: `None`; **`Measuring`** (khoá hết) trong lúc đo;
**`Pending`** trong cửa sổ `Results` và trong báo cáo `Applied` sau `ÁP DỤNG`.
Ở mức `Pending`, chuyển mode và `CLEAR ALL` **mở** — luôn phải có đường thoát —
còn `ĐO`, `PRESET LOAD/SAVE`, panel định tuyến (LINK/width/kênh, vì
`SnapshotBuffer::linked` cũ ~10 ms), panel tuning (`RunParams` đã đóng băng lúc
`Arm`) và bảng ACTIVE NOTCHES (nút FALSE xoá một notch giữa lúc quét) vẫn
**khoá**.

Báo cáo `Applied` **giữ console tới khi bấm `BỎ`**, không có timeout: kết quả
`clearedPrevious > 0 && placed == 0` nghĩa là **đã gỡ notch cũ và không đặt lại
được cái nào — phòng KÉM an toàn hơn trước khi bấm**, và đó là thứ không bao giờ
được biến mất im lặng.

Hộp thoại xác nhận chạy async, nên nó mang một **bộ đếm thế hệ**: mọi sự kiện
làm câu hỏi cũ mất nghĩa (restart device, đổi routing, đổi slot) tăng bộ đếm, và
một `OK` cũ tự bỏ qua. Kiểm theo "state != Idle" **không đủ** — một lần restart
lúc đang Idle lọt qua.

Restart thiết bị **không khoá được** (nó tự xảy ra), nên nó đi đường abort:
`onBeforeRestart` **abort + join** thread lane M **trước** khi stop detector, và
`micCapture_.clear()` nằm trong cùng khối drain. `abortAndJoin()` **join trước,
rồi mới** chạy `runOnce()` trên message thread — thứ tự ngược lại để hai thread
cùng ở trong máy trạng thái, và lane M có thể **arm lại cả một lần quét sau khi
đã abort**. Trả về `false` (máy không về được `Idle`) có câu riêng, khác hẳn câu
"phép đo của bạn bị huỷ".

#### Bất đối xứng preset (§4.8) — cùng câu này có ở `GIOI-THIEU.md`

Định dạng preset **không đổi**; notch phòng ngừa là notch bình thường nên
`savePreset` đã ghi chúng. Nhưng nạp lại đưa chúng vào model với
**`Origin::Preset`**, nên chúng **tự nhả sau 30 giây yên tĩnh** như mọi notch
preset khác. Muốn bảo vệ phòng ngừa quay lại đầy đủ thì **chạy `ĐO` lại**. Bất
đối xứng này (đặt thì vĩnh viễn, nạp lại thì tự nhả) nằm trong danh sách owner
phải xác nhận.

### 3.8 Hai chế độ giao diện và bộ nhớ cấu hình (1.4.0, lane U)

Spec: `docs/superpowers/specs/2026-10-18-dumb-geek-mode-design.md`. **Không đổi
hằng số DSP, topology, gain hay buffer.** Ba thứ chạm gần đường tín hiệu:

- **Peak meter đầu vào** cho bước 2 của wizard
  (`AudioEngine::setInputMeterEnabled` / `takeInputPeak`). Trong callback: chỉ
  đọc mẫu vào, `max(|x|)` mỗi kênh rồi `load`+`store` relaxed vào một
  `std::atomic<float>`; giới hạn bởi `min(numInputChannels, 8)`, bỏ qua con trỏ
  null; tắt thì không làm gì. Không cấp phát, không lock, không ghi mẫu ra (test
  `TheMeterNeverChangesAnOutputSample` so từng bit). Một đỉnh có thể mất khi GUI
  `exchange(0)` xen giữa — chấp nhận được cho một thanh mức để nhìn.
- **Khôi phục routing lúc khởi động** (`MainComponent::enableSettings` →
  `startAudio`). Thứ tự là phần an toàn: (1) 8 `SlotConfig` ghi vào engine **khi
  còn dừng**; (2) driver đã lưu thắng nếu có trên máy; (3) sau `start()`, nếu JUCE
  mở **thiết bị khác** (nó tự rơi về mặc định khi thiết bị đã lưu mất) thì mọi
  slot bị tắt qua `changeSlotConfig` trước khi detector nào chạy; (4) rate/buffer
  đã lưu đi qua đúng hook §6.5 `onBeforeRestart/onAfterRestart`; (5) kiểm slot
  với số kênh **chỉ ở tick đầu tiên số kênh > 0** — số kênh bằng 0 tới khi audio
  chạy, và so với 0 thì slot nào cũng "sai". Slot không khớp bị **tắt, không kẹp**.
- **Wizard** đổi thiết bị qua `DevicePanel::restartWith` (cùng hook) và ghi
  routing qua `changeSlotConfig` (restart cycle + `setWidth` + gating). Không có
  đường thứ hai tới engine.

`settings.json` do thư viện dùng chung `libs/host_settings` (target
`az_host_settings`, INTERFACE — người dùng biên dịch nguồn như một module JUCE)
đọc/ghi: ghi atomic qua file tạm; JSON hỏng → đổi tên `.bad`, dùng mặc định;
`schema` mới hơn → để nguyên và **không bao giờ ghi đè** (hạ cấp bản alpha không
phá cấu hình bản mới). Trí nhớ thiết bị chỉ bị thay bởi một thiết bị **đã mở
thành công** do người dùng chọn.

Engine vẫn chỉ mở 2 kênh vào / 2 kênh ra (`kNumChannels`); wizard chỉ liệt kê
kênh callback thật sự nhận. Mở rộng số kênh là một thay đổi audio path riêng.

## 4. Preset

File JSON `%APPDATA%/AZSoundtech/HandsFree/presets/*.json`: version, device
(chỉ metadata, không bao giờ chặn nạp), sampleRate **số** (không phải chuỗi
"48000 Hz"), bufferSize, danh sách notch đã khóa, và khối tùy chọn
`notchDefaults {Q, depth (trần)}` — chỗ duy nhất để Speech (Q=40/trần −18 dB) và
Music (Q=25/trần −10 dB) tồn tại, vì preset đóng gói trong repo chưa khóa notch nào
(nốt nào cũng vậy — một default mang notch tần số đoán mò sẽ cắt dB thật trên
mọi PA nó chạm).

**Format v2** (theo routing 8 slot): thêm section `"slots"` và mỗi notch mang
key `"slot"` (mặc định 0 khi vắng — file v1 cũ vẫn nạp được). Notch có `slot`
ngoài phạm vi [0, 7] bị **bỏ qua và đếm** vào `skippedNotchCount` — cả file
**không** bị từ chối vì một notch lạc slot.

Notch có key tùy chọn `lane` (0/1; thiếu = mọi làn); slot có key tùy chọn
`linked`. `lane` sai → từ chối cả file.

**Trạng thái nối dây (05/09/2026, chuỗi preset trọn vẹn)**: installer chép
`presets/Speech.json` + `Music.json` vào `$INSTDIR\presets`; `MainComponent`
ctor gọi `seedDefaultPresets(<exe dir>/presets → %APPDATA%/.../presets)` lúc
khởi động, **không bao giờ ghi đè** file người dùng đã có (thiếu thư mục nguồn
là no-op vô hại — repo/test/snapshot vẫn dựng được). GUI có hai nút
**LOAD… / SAVE…** dưới mục INTERFACE: LOAD nối vào `MainComponent::loadPreset`,
SAVE gom trạng thái notch đang publish (qua `copySnapshot`) rồi
`PresetManager::saveToFile`. Từ khi hợp nhất với lane S (05/09/2026), SAVE ghi
**một notch cho mỗi (slot, làn, index)** kèm key `lane` — không gộp hai làn lại
nữa, vì ở chế độ INDEP hai làn mang notch khác nhau và gộp là mất sạch notch
làn 1 — và ghi thêm section `"slots"` mang routing cùng cờ `linked` của từng
slot đang bật, để trạng thái LINK sống sót qua vòng lưu → nạp. `sampleRate` lấy
từ snapshot để file luôn mở lại được. FileChooser bất đồng bộ được chốt bằng
`Component::SafePointer` (tránh UAF khi cửa sổ đóng lúc hộp thoại còn mở).

Loader: lỗi version → từ chối ngay kèm trích version lạ; >16 notch **trên mỗi
(slot, làn)** hoặc trùng index **trong cùng một (slot, làn)** → từ chối (slot
notch đánh địa chỉ theo index, "người sau thắng" nghĩa là preset tai nghe ≠
preset trong file); hai notch cùng index nhưng khác làn là **hợp lệ**, còn
`lane` = −1 (mọi làn) đụng với bất kỳ làn nào ở cùng index → từ chối; notch
trên Nyquist của **file** → từ chối
(file tự mâu thuẫn), notch trên Nyquist của **device hiện tại** → nạp bình
thường, đánh dấu AboveNyquist giữ nguyên tham số (D-00).

Từ 1.2.0 `savePreset` ghi `deepestDb` (độ sâu phòng đã cần) chứ không phải bậc
đang đứng lúc bấm SAVE, và ghi cả `notchDefaults {Q, depth}` từ tuning đang
chạy — trước đó `savePreset` không set `notchDefaults`, nên nạp lại rơi về mặc
định −12 dB của `PresetNotchDefaults` và trần bị hạ **một bậc** (−18 → −12) mà
không ai báo. Độ sâu sâu hơn −24 dB trong file bị **kẹp về −24** lúc adopt, cho
mọi Origin, và `adoptPreset` ghi một dòng `juce::Logger` đếm số notch bị kẹp
(Q12). `adoptPreset` cũng có thể re-Set một index đang Active mà không clear
trước: từ 1.2.0 đường đó rơi vào nhánh **ramp** (không reset) **đúng khi** tần
số/Q trong preset khớp **chính xác** giá trị đang chạy ở index đó — nạp preset
đè lên notch đang sống thì chuyển mượt 10 ms chứ không xóa state filter; lệch
tần số hoặc Q thì vẫn reset như cũ.

Từ fix round Task 9 (`b8e3f25`), `loadPreset` cũng đọc lại trần ở chiều nạp
(Q11): nếu file preset **có** khối `notchDefaults`, trần đó được áp cho mọi
slot đang dùng tuning Global (slot Custom giữ trần riêng); file **không có**
khối đó (v1, hoặc lưu trước khi tính năng này tồn tại) thì không đụng tới trần
đang chạy — tránh áp nhầm fallback −12 dB của `PresetNotchDefaults` mỗi lần mở
lại một file cũ không mang khối này. **Lưu ý cho tester**: một preset lưu sau
khi vừa hú sẽ nạp lại notch ở `deepestDb` (có thể tới −24 dB) bất kể slider
đang để bao nhiêu — cắt nhiều hơn một file lưu trên 1.1.3, nhưng luôn theo
hướng an toàn (chỉ cắt thêm, không bao giờ khuếch đại).

**⚠️ Cảnh báo trần NÔNG hơn (fix round 2, `fba2626`) — đọc trước khi bấm
LOAD trên dàn thật.** Cơ chế trên là hai chiều: nạp một file mà trần **nông
hơn** trần đang chạy (ví dụ `Music.json` trần −10 trong khi rig đang đứng ở
−18/−24) kéo **mọi notch Detector** đang sâu hơn trần mới lên ngay ở tick kế
tiếp của detector — nhánh `if (n.depthDB < ceiling)` tại
`NotchController.cpp:792-805` (bên trong `if (n.origin == Origin::Detector)`
mở ở `:752`) đẩy một `pushRetuneLocked` reason `Ceiling`, ramp 10 ms — tức tới **+14 dB**
năng lượng quay lại đúng tần số vừa hú. Trần **sâu hơn** thì 0 dB ngay lúc nạp,
chỉ mở đường đào sâu hơn về sau. Preset/Manual/Soundcheck có trần riêng (Q8) và
không bị kéo. **Mở âm lượng thấp trước khi LOAD, đừng LOAD giữa bài.**

Trần không nhất thiết rơi đúng bậc combo (Q13). Từ fix round 2, `TuningPanel`
và `SlotPanel` hiện giá trị ngoài danh sách đó như **chữ** (vd. "−10 dB",
"25") thay vì bỏ trống hay reset — và giữ nguyên số đó cho tới khi người vận
hành thật sự chọn một mục trong danh sách; chạm vào một combo KHÁC không còn
âm thầm đẩy Q 10 / −6 dB lên mọi slot Global (N2, đã đóng).

**Vẫn còn lệch, không phải việc của lane G:** mặc định `notchDefaults.depthDB`
của `PresetManager` là −12 dB trong khi `NotchController::kDefaultNotchDepthDb`
là −18. File do app này LƯU ra đã mang `notchDefaults` nên không dính, nhưng
một preset viết tay không có khối đó vẫn im lặng nhận trần −12.

## 5. Tổng hợp các giới hạn an toàn

| Nguy cơ | Chắn bằng |
|---|---|
| Notch thành máy khuếch đại hú (depth dương) | Từ chối ở PresetManager + NotchChain + Biquad |
| Pole ngoài vòng tròn đơn vị → output bùng | Guard Q/freq/rate ở mọi overload biquad |
| Denormal blow-up sau im lặng dài | `ScopedNoDenormals` đầu callback |
| Allocation/lock trên luồng audio | Zero-alloc theo thiết kế; atomics cho mọi state cross-thread; test ràng buộc |
| Drop tap im lặng biến thành giả broadband | `getTapDropCount()` đếm công khai |
| Timeline discontinuity sau đổi rate | `Detector::reset()` xóa cửa sổ phân tích |
| Notch oan harmonic nhạc | Trừ điểm 1.4×–4.1× của notch đã khóa |
| Race GUI ↔ detector | Snapshot mutex, caller-owned copy |
| Notch mồ côi làn 1 khi thu về mono | `setWidth` push Clear cho làn rời slot |
| Đổi độ sâu giữa dòng tín hiệu thành tiếng "cạch" | `Biquad::rampNotchDepth` giữ state, nội suy 10 ms; chỉ đi đường này khi cùng `freq`/`Q` |
| Ramp khuếch đại giữa chừng | Chứng minh tổ hợp lồi `A_n ≤ 1 ≤ 1/A_d` + test đo `\|H\|` tại 5 điểm giữa ramp |
| Notch sâu hơn −24 dB từ file preset | Kẹp ở `setNotchImpl` cho MỌI Origin, có log (Q12); `pushRetuneLocked` từ chối |
| "Nhớ phòng" / `deepestDb` cũ vượt trần mới của slider | Kẹp `deepestDb` về trần **mỗi tick** vô điều kiện, VÀ kẹp lại mục tiêu reclamp ngay lúc dùng (M-B) |
| Nạp preset trần NÔNG hơn kéo notch Detector đang sâu hơn lên ngay (tới +14 dB tại bin đang hú) | Ramp 10 ms giới hạn biên độ một bước; Preset/Manual/Soundcheck mang trần riêng (Q8), không bị kéo; tester được cảnh báo mở âm lượng thấp trước khi LOAD |
| Sweep vượt mức | `SoundcheckSignal` kẹp `jlimit` vào `kSoundcheckMaxPeak` = 0.1f (−20 dBFS) tại **CẢ** chỗ đặt **lẫn** chỗ dùng; kẹp cuối đường ±1.0f vẫn nằm **SAU** điểm tiêm (`src/app/AudioEngine.cpp:852-893` trước `:911-927`) |
| Thread lane M chết giữa lúc phát | Ramp-out do **chính callback** sinh; nó tự đặt `scOutChannel_ = -1`. Không cần thread nào khác còn sống |
| Ramp-out bắt đầu ở envelope 0 = cắt phựt ở buffer lớn | Message thread chỉ **xin** (`scRampOutRequested_`); **callback chốt** `scRampOutAtSample_` ở block đầu tiên nó thấy cờ, nên envelope luôn khởi đúng ở 1.0 |
| Restart thiết bị giữa lúc đo | `onBeforeRestart` abort + **join** lane M **TRƯỚC** khi stop detector; `micCapture_.clear()` trong cùng khối drain; `audioDeviceAboutToStart` xoá cả tám atomic soundcheck |
| Driver tự restart (ASIO reset / đổi buffer / đổi rate trong control panel) | Không đi qua hook của app. `AudioEngine::onDeviceStopping` thấy detector còn chạy thì chạy `onBeforeRestart` (abort lane M, join 8 detector) **trước** khi ring bị xoá; `onDeviceStarted` hẹn `onAfterRestart` qua message loop (sửa 2026-10-20, review I1) |
| Chỉ số kênh ngoài phạm vi sau restart | Kiểm lại **MỖI callback** với số kênh của **chính callback đó** (`src/app/AudioEngine.cpp:686-689`) |
| Tắt làn bằng `continue` đóng băng state DF1 ⇒ "cạch" lúc mở lại | `NotchChain::clearState()` mỗi block cho làn đang tắt — **state-only**, không đụng `rampRemaining_` (dùng `reset()` sẽ làm kẹt ramp độ sâu của lane G) |
| Phát sweep vào một phòng đang ngân | Cổng nền 0,5 s so với **ngưỡng peakiness sống của detector**, băng 100 Hz–6 kHz, **hỏng theo hướng đóng**; kênh ngõ ra chỉ được arm **SAU** khi cổng qua; và `arm()` từ chối khi RING RISK ≥ RISING |
| Đề xuất soundcheck nông hơn slider DEPTH đang để | `max(đề xuất, slider)` ở **cả hai** chỗ gọi `setNotch` — kẹp cuối trước PA |
| Sample/NaN/Inf lọt ra driver | **MỚI 27/08/2026**: output clamp ±1.0 + sanitize NaN/Inf trước khi ghi ra driver |
| Tràn stack test rig từ khi FFT 2048 | Test binary link `/STACK:8388608` (`tests/CMakeLists.txt`) — state của detector/scorer phình theo FFT rộng |
| Tràn stack 1 MB của Windows khi dựng MainComponent | 8 NotchController nằm **heap** (`unique_ptr`) — từ lane S (dò theo làn) mỗi controller mang **hai** bộ phân tích: hai `Detector`, hai `CandidateScorer` (mỗi cái history 128×1025 float), hai mảng persistence — ~1.1 MB/controller thay vì ~550 kB; 8 cái by-value là ~8.8 MB thay vì ~4.4 MB, đo được segfault |
| Logger chặn detector thread | Hàng đợi có cap 4096, bỏ + đếm; sink gọi ngoài modelMutex_ |

## 6. Những gì hệ thống cố tình KHÔNG làm (v1)

- **Không adaptive AFC/NLMS** — filter thích ứng liên tục; phạm vi v1 là
  detect-and-notch, đơn giản hơn để tin được trên sân khấu.
- **Không macOS/Linux/plugin** — standalone Windows only.
- **Không cloud sync preset** — local only.
- **Không licensing** (D-07) — freeware; mã license nằm chờ trong repo.
- **Không phủ dưới ~117 Hz @ 48 kHz** (5 × sample rate / 2048) — giới hạn
  hình học của phép chấm điểm annulus; đã hạ từ ~234 Hz nhờ FFT 2048.

## 7. Log session và nhãn (lane D từ v1.1.2; `notch_retune` thêm ở v1.2.0)

App ghi một file mỗi lần chạy vào `%APPDATA%\AZSoundtech\HandsFree\logs\session-YYYYMMDD-HHMMSS-mmm.jsonl`,
mỗi dòng một object JSON có `t` (ms từ lúc mở app) và `ev`. Giữ 30 file mới nhất.

| `ev` | Khi nào | Mang gì |
|---|---|---|
| `session_start` | mở app, sau khi mở device | phiên bản app, OS, device, sample rate, buffer, cấu hình 8 slot (`width`, kênh, `linked`); `log_schema` (hiện **3**; log không có trường này là bản 1); `nn_model` + `nn_feature_set` + `nn_authority` (`shadow` / `assist`, C2) của bộ phân loại (vắng khi không nạp được model) |
| `mode` | ngay sau `session_start` (mode lúc mở phiên), rồi mỗi lần bấm Bypass / Auto / Soundcheck | `mode` |
| `tuning` | đổi DETECTION toàn cục (`slot: -1`) hoặc tuning riêng của slot | `rise_ms`, `persist`, `q`, `depth_db`, `thr` |
| `notch_set` | detector đặt notch, hoặc notch từ preset / tay | slot, làn, index, Hz, Q, depth, `origin`; với detector thêm điểm số tách trục (`p_norm`, `rise`, `novelty`, `penalty`, `asymmetry`) và `ctx`: phổ 1025 bin lúc quyết định (`now`), phổ mà trục rise đã so (`ref`, kèm `ref_age_ms`), phổ làn kia cùng vòng (`other_lane_now`); `nn_score` (lane C1b, 0..1, 3 chữ số có nghĩa) chỉ với notch detector và chỉ khi bộ phân loại có ý kiến — **vắng, không bao giờ là 0**, khi không có |
| `candidate_features` | ứng viên suýt đạt nhưng KHÔNG đặt notch (lane C0) | scalar của ứng viên và 11 biên độ quanh đỉnh (`near`); từ lane C1b thêm `nn_score` theo cùng quy tắc với `notch_set` |
| `notch_retune` | lane G đổi độ sâu một notch đang chạy | slot, làn, index, Hz, Q, `depth_db` (mới), `from_db` (cũ), `origin`, `reason`: `deepen` / `release` / `reclamp` / `ceiling`, `age_ms` (tính từ lúc ĐẶT, không phải từ lần retune trước) |
| `notch_clear` | notch rời model | `reason`: `manual` / `clear_all` / `auto_release` / `width_change` / `verdict_false` / `partial_apply_unwind`, `age_ms` |
| `verdict` | bấm GOOD / FALSE trên bảng ACTIVE NOTCHES | `verdict`, `age_ms` |
| `preset_load` | nạp preset xong | `file` (chỉ TÊN file), `adopted` (số notch thực sự nhận), `skipped` (số notch bị bỏ: slot ngoài dải + notch làn R trên slot mono), `ceiling_applied` (bool, luôn ghi — file có mang khối `notchDefaults` và có slot Global để áp không), `q`/`depth_db` (trần vừa áp, chỉ khi `ceiling_applied` là true — đọc lại SAU clamp, cùng tên/kiểu với sự kiện `tuning`) |
| `soundcheck_start` / `_output` / `_result` / `_apply` / `_abort` | lane M (1.3.0), khoá dispatch là **`ev`** | xem `docs/superpowers/specs/2026-09-15-active-soundcheck-design.md` §4.7. `ring_risk` là **null** khi chưa chấm được khung nào, **không phải 0.0**. `soundcheck_apply` ghi **một dòng mỗi slot**, có trường `slot`, và mang hai tín hiệu lỗi riêng `skipped_other_slot` / `skipped_bad_lane` (`skipped_live` cố tình **không** có: nó là tập con của `refused`). `soundcheck_abort.at_output` là chỉ số lượt đo **đang dở**, không phải lượt cuối đã xong. `tools/logstats.py` không cần nhánh nào cho năm `ev` này |
| `session_end` | đóng app | `dropped_events` (ước lượng, xem dưới), `dropped_candidates`, `nn_calls` / `nn_us_p99` / `nn_us_max` (lane C1b: số lần chấm và thời gian một lần chấm trên detector thread, micro giây; chỉ khi có bộ phân loại; p99 là cận trên theo nhóm 2^k tick, lấy slot xấu nhất), `write_failed` — `true` nghĩa là **file bị cụt** vì một lệnh ghi bị từ chối (đầy đĩa, handle mất), không phải "phiên yên tĩnh" |

Cam kết: **không có audio** trong log — chỉ magnitude phổ (3 chữ số có nghĩa), không tên
người, không gửi đi đâu. Ghi từ thread riêng (`SessionLogger`), không bao giờ từ audio
thread; hàng đợi 4096 dòng, quá thì bỏ và đếm vào `dropped_events` ở dòng `session_end`.
Sự kiện của `NotchController` đi qua một outbox 64 phần tử và chỉ được đẩy ra **ngoài**
`modelMutex_` trên detector thread (spec D-6), nên nút CLEAR ALL không bao giờ chờ I/O.

**Hai `age_ms` không cùng đồng hồ.** `verdict.age_ms` là tuổi theo **đồng hồ tường** của
GUI tính từ lần đầu bảng ACTIVE NOTCHES nhìn thấy notch đó; `notch_clear.age_ms` là tuổi
theo **đồng hồ sống của detector** — đồng hồ này *đứng lại* khi tap chết (D-06). Mất tín
hiệu 10 giây thì `verdict.age_ms` vẫn cộng đủ 10 giây còn `notch_clear.age_ms` thì không:
hai số lệch nhau đúng bằng thời gian tap chết, và đó là hành vi đúng của cả hai.

`FALSE` vừa ghi nhãn vừa xóa notch (đó là điều người vận hành muốn — D-2); `GOOD` chỉ ghi
nhãn. `ref` là **đúng frame scorer đã so** (mới nhất có tuổi ≥ 0,45 × rise), không phải
frame tra lại theo `rise_ms` (D-7). Tóm tắt một file: `python tools/logstats.py <file>`.
Lane C (huấn luyện model THẬT) mở khi có ≥ 300 verdict từ ≥ 3 session. Từ lane C1b app đã chạy bóng một model **chưa huấn luyện** (`nn_model: untrained-fixture-v1`): `nn_score` vô nghĩa cho tới khi model thật được huấn luyện từ log; không đọc nó như xác suất hú, và với quyền `shadow` của model này nó không chạm quyết định notch nào (C2: chỉ một model có quyền `assist` mới đào sâu được độ sâu khởi điểm, mục 7.1b).

**Kích thước.** Một dòng `notch_set` có `ctx` là dòng nặng nhất: trên slot stereo nó mang
ba mảng 1025 bin (`now`, `ref`, `other_lane_now`) → **đo được 19,5–19,7 KB/dòng** (log thật
của test teardown; tối đa ~23 KB nếu mọi giá trị đều dùng hết 3 chữ số có nghĩa). Ở chế độ
LINK, **một** lần xác nhận đặt cả cặp nên phát **hai** sự kiện Set (~40 KB). Một show 3 giờ
với ~300 lần đặt notch rơi vào khoảng **6–14 MB** tùy LINK. `keepFiles = 30` chặn tích lũy.

### 7.1 Từ log tới model: đường huấn luyện và cổng (lane C1c, chỉ offline)

Verdict `good` / `false` của soundman là nhãn; mỗi `notch_set` của detector có verdict thành một hàng
huấn luyện (16 đặc trưng tính từ chính các trường trong dòng đó, cộng 11 bin quanh đỉnh lấy từ `ctx.now`).
`tools/nn/` làm dataset → huấn luyện (numpy, chia tập **theo session**) → đánh giá trên các session giữ lại → **cổng**
(`tools/nn/gate.py`): dữ liệu phải thật (log phải mang `app_version` dạng `X.Y.Z`, `log_schema` ≥ 2 và không dấu hiệu tổng hợp); ≥ 300 hàng từ ≥ 6 session;
tập giữ lại ≥ 60 hàng, ≥ 30 mỗi nhãn, từ ≥ 2 session; AUC ≥ 0,80, hơn AUC của `score` hiện tại ≥ 0,05, và cận dưới khoảng tin cậy 95 % của AUC không thấp hơn AUC của
`score`; giữ ≥ 95 % hú thật thì bắt ≥ 30 % đặt oan (các sàn thống kê là chốt tạm, owner chưa duyệt). Một lần đặt LINK (hai dòng `notch_set`) là một hàng. Một test trong ctest từ chối mọi model
nhúng trong app (đúng các file CMake nhúng) không phải `untrained-*` mà thiếu báo cáo đạt cổng cạnh nó; máy không có Python thì test này trượt, không bỏ qua. Hôm nay **không có** model nào qua cổng: app vẫn chạy bóng một model chưa huấn
luyện, nên không gì ở đây đổi âm thanh (0 dB). Qua cổng cũng chỉ là "được nhúng để chạy bóng với score có nghĩa", chưa phải quyền quyết
định notch. Tập tổng hợp để thử đường ống không bao giờ qua cổng. Hướng dẫn chạy: `tools/nn/README.md`; thiết kế: spec lane C1 §8.

### 7.1b Mạng nơ-ron chỉ làm sâu độ sâu khởi điểm (lane C2, núm K1 — khoá, 0 dB trong bản phát hành)

Thiết kế: spec `ai-drive-design` §4. Quyền của model nằm trong chính file trọng số: `"authority": "shadow" | "assist"`
và `"assist_threshold"` (0,5 – 1,0). Thiếu, sai chính tả, NaN, ngoài miền → `shadow`; `CandidateClassifier` không
bao giờ cấp nhiều hơn file ghi rõ và hợp lệ. Model nhúng (`untrained-fixture-v1`) không có hai trường này và có sha
được ghim, nên luôn là `shadow`. `assist` chỉ do `tools/nn/export_assist.py` ghi, sau khi `gate.py --for assist`
đạt (D5: trên các session giữ lại, ≥ 60 dòng mạng sẽ boost và ≥ 95 % trong đó là hú thật; cổng shadow cũ vẫn phải
đạt, không ngưỡng nào bị nới; dữ liệu thật). Test ctest `nn_embedded_model_gate` đánh rớt mọi model nhúng ghi
`assist` mà thiếu báo cáo assist khớp sha, và mọi model `untrained-*` / `synthetic-*` ghi `assist`.

Trong app, `MainComponent::refreshNetworkActs()` tính `networkMayAct = (chế độ AI yêu cầu = TỰ LÁI) && model có
quyền assist && engine ở AUTO && lane M không đang đo` và gọi `NotchController::setNetworkActs (bool, float)` cho
từng slot — mỗi lần đổi chế độ AI, đổi mode engine, đổi trạng thái lane M, và mỗi tick. Đó là **một atomic float
relaxed** (−1 = tắt) và là thứ AI duy nhất đường detector đọc. Trong `placeConfirmed`, lời gọi `shadowScore` ở
điểm B được dời lên trên bước chọn độ sâu; bước 2b: nếu `networkActs && origin == Detector && nn >= ngưỡng &&
score_detector >= kConfirmScore` thì `depthDb = min(depthDb, -12)`. Sau đó vẫn là các bước cũ: trí nhớ phòng
(chỉ làm sâu thêm), `max(depthDb, trần)`, và ghi đè của Soundcheck luôn là bước cuối. Khi (và chỉ khi) kết quả sâu
hơn thật so với không có bước 2b, notch được ghi `Author::Network` (Origin vẫn Detector) và dòng log `notch_set`
có `nn_assist: "depth"`; `session_start` có `nn_authority`.

Chứng minh bằng test (`NetworkAct.*`): mạng ép ra "không hú" thì lệnh và sự kiện y hệt không có classifier; mạng ép ra
"hú" bật quyền thì sau **mỗi block** tập (làn, index, Hz) đang sống y hệt, không notch nào nông hơn, có ít nhất một
block sâu hơn; trần −6 → không đổi và không ghi công cho mạng, trần −10 → dừng ở −10, không −12; Soundcheck không bị
đụng; boost chỉ thêm đúng một bậc nhả (~10 s); model nhúng không bao giờ bật được ở mọi chế độ AI. Phạm vi: vòng hở
(tín hiệu bơm vào), vòng kín thuộc về buổi nghe alpha. **Biết rõ:** trí nhớ phòng ghi độ sâu sâu nhất
của notch lúc nhả, nên một notch được boost lên −12 rồi tự nhả sẽ khiến một lần hú lại ở đúng bin đó trong 5 phút
bắt đầu ở −12 kể cả khi mạng đã tắt. Độ sâu đó không đổi (chỉ làm sâu thêm, trong trần), nhưng **ghi công** đã sửa: mục
trí nhớ mang cờ `networkBoosted` (đặt khi notch nhả do mạng đào sâu, đi theo độ sâu thắng ở lần gộp), và lần đặt lại
sâu hơn nhờ mục đó được ghi `author: network` + `nn_assist: "memory"` thay vì `detector` trơn, để `logstats` / `copilot`
/ `dataset` không đọc độ sâu của mạng như bằng chứng của detector; ghi ở D15 mục 9. K2 (xác nhận sớm một block) **không
làm** — lợi ≤ ~21 ms và có thể sinh notch detector không đặt.

### 7.2 Log schema 4, tác giả notch và AI giám sát (lane L3a — 0 dB)

Thiết kế đầy đủ: [`superpowers/specs/2026-11-09-ai-drive-design.md`](superpowers/specs/2026-11-09-ai-drive-design.md).

**Tác giả không phải Origin.** `Origin` (Detector / Preset / Manual / Soundcheck) quyết định *chính sách* của một
notch: trần nào, có leo thang không, có tự nhả không. `Author` (Detector / Human / Network / Llm) chỉ *ghi công*.
Mỗi notch trong model mang `placedBy`, `lastChangedBy` và `nid` (số định danh cấp một lần, không tái dùng trong
một lần chạy; notch đặt lại sau khi bị xoá nhận số mới). Không quyết định nào của detector đọc các trường này,
và `NotchCommand` xuống audio thread không đổi. Quy tắc gán: detector đặt / đào sâu / thang nhả / tự xoá →
`detector`; nạp preset, ÁP DỤNG của soundcheck, chấm FALSE, CLEAR ALL và mọi lời gọi từ message thread →
`human`. `network` và `llm` chưa được sinh ra ở pha này.

**Schema 4.** `session_start` có `log_schema: 4` và `ai_mode`. Mọi dòng `notch_set` / `notch_retune` /
`notch_clear` có `author` và `nid`. Bốn sự kiện mới:

| Sự kiện | Khi nào | Trường |
|---|---|---|
| `ai_mode` | đổi nấc công tắc AI | `mode`, `effective_llm`, `effective_network` |
| `ai_call` | kết thúc một lượt AI giám sát | `trigger`, `gen`, `ms`, `status` (`ok` / `failed` / `timeout` / `stale` / `cancelled`), `usage` |
| `ai_proposal` | một đề xuất qua được kiểm | `gen`, `slot`, `nid`, `tool`, `hz`, `target_db` / `hold_s`, `reason` |
| `ai_decision` | đề xuất bị từ chối, bị bỏ, hết hạn, hoặc cũ | `gen`, `slot`, `nid`, `tool`, `decision`, `refusal` (khi bị từ chối), `reason` (khi hết hạn vì không còn đúng hoặc bị thay thế) |

`tools/logstats.py`, các luật của `copilot.py` và `tools/nn/dataset.py` chỉ tính thứ detector tự làm: dòng có
`author` khác `detector` bị loại khỏi các luật đếm notch và khỏi tập huấn luyện (đếm riêng). **Ngoại lệ (C2, D8):**
một `notch_set` có `author: "network"` kèm `nn_assist: "depth"` (hoặc `"memory"`: độ sâu khởi điểm lấy từ trí nhớ phòng mà một
notch do mạng đào sâu đã để lại) vẫn là notch detector chọn (mạng chỉ làm sâu bậc đầu):
nó vẫn thành một hàng huấn luyện gắn `"nn_assist": true` (manifest đếm riêng `nn_assist_rows`), vẫn tính là notch
của detector trong `copilot.py`, nhưng độ sâu khởi điểm của nó không được coi là bằng chứng "chạm trần" — chỉ độ sâu
detector tự đào sau đó mới tính. Log schema 1–3 đọc y như trước.

**Chế độ.** `AiMode { off, shadow, suggest, act }` lưu trong settings; `act` đã lưu bị hạ về `suggest` mỗi lần
mở app. Mỗi tay lái bị kẹp ở trần của nó: LLM tối đa `act` (L3c: nấc `TỰ LÁI` chỉ chọn được khi có khoá + đồng ý + máy ở AUTO + không có cầu dao phán đoán khoá, và phải qua bước `XÁC NHẬN`; mỗi lần mở app hạ về `suggest`), mạng nơ-ron tối đa `shadow` (C2: trừ khi model nạp có quyền `assist`, khi đó `act`; model nhúng thì không bao giờ — mục 7.1b; khi có model `assist`, câu giải thích `TỰ LÁI` và bước xác nhận thêm MỘT câu cố định nói mạng cũng có thể đào sâu bậc đầu của notch mới, không nằm trong `ĐÃ ÁP DỤNG`). `off`
dừng cả việc chấm điểm bóng (`NotchController::setShadowScoringEnabled`, một atomic chỉ chặn lời gọi chấm điểm
và các trường `nn_*` trong log).

**AI giám sát (`AiSupervisor`).** Chạy trên message thread, không có lời gọi nào vào `NotchController` làm đổi
notch (một test dò mã nguồn và một test trên `MainComponent` thật — đưa kết quả hợp lệ qua đúng đường nhận rồi
so toàn bộ snapshot notch trước/sau — giữ điều đó). Nó ghi `supervisor-state.json` (schema 2: notch đang sống
kèm `nid`, độ sâu, trần, `next_rung_db` — bậc duy nhất được phép đào tới (bậc kế của thang, hoặc chính trần
nếu trần nằm giữa hai bậc; do cùng một hàm với bộ kiểm C++ tính), `null` nếu không còn —, origin, tác
giả, `seen_s` — số giây kể từ khi bộ giám sát thấy notch lần đầu, không phải tuổi notch; nguy cơ hú từng
slot), chạy tiến trình phụ ở chế độ `--supervise` trên một
`SidecarRunner` riêng, và nhận về **một đối tượng JSON gồm các lệnh có kiểu** — `propose_deepen`,
`propose_hold`, `propose_release`, `no_action`, mỗi lệnh kèm lý do dạng enum. Lời văn của model bị bỏ trước khi
ra khỏi tiến trình phụ, nên bộ lọc cụm từ của ô hỏi AI không tham gia đường này. Phía C++ là ranh giới tin cậy:
bộ đọc từ chối cả đầu ra nếu sai dạng, sai thế hệ hoặc quá 8 lệnh, và từ chối từng lệnh có số không hữu hạn,
sai kiểu, ngoài miền hoặc thừa trường; bộ kiểm từ chối lệnh nhắm `nid` không còn sống, lệch tần số quá một bin,
notch không phải do detector đặt, đào sâu mà không sâu hơn / vượt trần / không đúng bậc kế tiếp, và **nhả khi
nguy cơ hú của slot không ở mức thấp nhất** (`ring_risk_not_low`). Tiến trình phụ kiểm cùng luật bậc thang
(`not_next_rung`) nên model được báo ngay thay vì bị từ chối sau khi lượt gọi đã tốn tiền. Mỗi tick, mọi đề
xuất đang hiện được kiểm lại với trạng thái hiện tại; cái nào không còn qua thì bị gỡ và ghi `ai_decision`
`expired` kèm lý do (đề xuất bị cái mới thay thế: lý do `superseded`).

Nhịp gọi: theo sự kiện (một bin có ≥ 3 lần đặt trong 10 phút; một notch ở trần ≥ 30 s; nhịp 10 phút nếu bảng
notch đổi), cách nhau ≥ 120 s tính từ lượt trước hoặc từ lúc mở app, ≤ 12 lượt/giờ, ≤ 40 lượt mỗi tiến trình.
Thời điểm bắt đầu các lượt gọi được lưu trong settings (`ai_call_starts_ms`, giờ đồng hồ) nên trần theo giờ
sống qua restart (nạp lại khi `enableSettings()` — lúc dựng `MainComponent` settings chưa có, một test trên
`MainComponent` thật giữ đường này); mốc tới 60 s trong tương lai được tính như "vừa xong", xa hơn thì bỏ (một
mốc xa tương lai không được phép khoá AI mãi; đổi lại, chỉnh lùi đồng hồ có thể trả lại ngân sách). Ba lượt tự
động hỏng liên tiếp (`failed` / `timeout`, kể cả không ghi được file trạng thái) thì tạm dừng tới khi đổi nấc
AI (chưa có nút gọi tay trong app). Khi engine không ở AUTO (BYPASS, SOUNDCHECK, đang đo) đề xuất đang hiện
được **đóng băng**: không kiểm lại, không hết hạn (thời gian đóng băng không tính vào tuổi đề xuất), chỉ mất khi
người bấm `BỎ` hoặc khi rút đồng ý / xoá khoá (gỡ hết, ghi `ai_decision` `expired` lý do
`consent_withdrawn`); về AUTO thì kiểm lại như thường. Mức nguy cơ hú đưa vào bộ kiểm đi qua cùng bộ trễ
750 ms với chip RING RISK: lên tức thì, xuống trễ — nên một frame hú lẻ **vẫn** gỡ đề xuất nhả (cố ý, nghiêng
về an toàn); cái bộ trễ ngăn là việc mức đó rơi lại ngay sau một tick rồi đề xuất mới lại được chấp nhận. Không gọi khi BYPASS, SOUNDCHECK, đang đo lane M, chưa đồng ý, chưa có
khoá, hoặc ô hỏi đang chạy (hoãn, không bỏ). Bộ đếm thế hệ tăng — và lượt đang chạy bị huỷ — khi restart
thiết bị, nạp preset, CLEAR ALL, đổi mode engine, đổi nấc AI, **rút đồng ý hoặc xoá khoá** (hai đường sau còn
xoá cả trigger đang chờ và câu trả lời "dùng được" đã nhớ — D20: cache đó theo SỰ KIỆN, không theo đồng hồ; khoá xoá ngoài app chỉ thấy ở sự kiện kế tiếp hoặc khi cầu dao 3 lượt hỏng nhảy).

Hạn giờ, một chỗ định nghĩa: mỗi request HTTP 30 s (`--timeout=30`), cả lượt 90 s (`--deadline-s=90`; vòng
công cụ tối đa 6 lượt; hết hạn thì tiến trình phụ trả các lệnh đã ghi được, không có lệnh nào thì báo lỗi),
app kill tiến trình ở 105 s (`kWatchdogMs`, `static_assert` ≥ hạn + 10 s).

**Áp dụng và hoàn tác (lane L3b — mức ra đổi chỉ khi người bấm).** Đường duy nhất AI chạm vào notch là
`AiSupervisor::applyShownProposal(id, HumanClick)` → `AiApplyLedger::apply` → ba cổng của `NotchController`
(`retuneNotch`, `holdNotch`, `requestRelease`), có một test cấu trúc đếm số file gọi chúng. Trước đó
`validateApply` chạy lại bộ kiểm *hiện* (`validateProposal`) trên trạng thái **đọc lại ngay lúc bấm**, cộng các từ chối
thuần chính sách: đề xuất cũ (`epoch` lệch: restart thiết bị, nạp preset, CLEAR ALL, đổi mode engine, đổi nấc AI,
rút đồng ý), engine không ở AUTO, lane M đang đo, nấc AI dưới `GỢI Ý`, nhả khi nguy cơ hú còn (điểm ≥ 0,55 ×
`kConfirmScore` = 0,385, hoặc mức giữ 750 ms không thấp), đang có nhả / hold, lần nhả trước < 120 s, lần nhả thứ 3 của cùng
một lượt, đào sâu / hold trên notch đang nhả (`notch_releasing`), hold lần hai (`hold_already_active`). Controller kiểm lại lần nữa dưới khoá mô hình. Mức đổi: **đào sâu** ≤ 6 dB (đúng bậc kế tiếp, trong trần,
dốc 10 ms giữ trạng thái bộ lọc, không đổi Q); **hold** 0 dB (30–600 s đồng hồ yên lặng đứng yên); **nhả** bậc đầu
**10 s sau cú bấm** (đồng hồ yên lặng được ĐẶT, không cộng dồn, nên một cú bấm ngay sau bậc của thang thường vẫn chờ đủ 10 s),
rồi một bậc mỗi 10 s (−12 xoá sau 20 s, −24 xoá sau 40 s), không bao giờ vượt độ sâu notch đó đang có. **Hoàn tác** chỉ trả về
độ sâu < 0 dB và nông hơn tối đa một bậc; hoàn tác nhả đào lại tối đa MỘT bậc mỗi lần bấm; mục cũ bị chặn khi còn mục đào sâu
mới hơn trên cùng notch (`HOÀN TÁC HẾT AI` đi ngược chuỗi nên vẫn chạy); từ chối khi lane M đang đo / engine ở SOUNDCHECK (BYPASS
thì được — tap vẫn nuôi detector và có người ngồi bàn); lane M bắt đầu đo gọi `invalidate()` (huỷ nhả đang leo). Ở bản L3b (1.8.0) `LLM` còn bị trần `kLlmAiCeiling = Suggest`
chặn tự áp dụng (`ModeBelowAct`); lane L3c (1.9.0) nâng trần lên `Act`, xem đoạn "Tự lái của LLM" bên dưới.

**Giao diện (không có logic mới về âm thanh).** `AiSupervisor::applyVerdicts()` (chỉ đọc thật sự: kiểm trên trạng thái tick giám sát gần nhất đã chụp, KHÔNG gọi `readState()` —
vì `MainComponent::readAiState` đổi `aiRiskHold_`) trả cho mỗi đề xuất "áp dụng được không / vì sao không"; `ÁP DỤNG`
sáng theo nó và câu từ chối là **một câu cố định cho mỗi giá trị** của `AiRefusal` (và của trạng thái controller,
`AiApplyStatus`) — vòng test đi qua mọi enumerator. Nút hành động trên **id** (không phải số thứ tự dòng); dòng đã biến
mất giữa lúc vẽ và lúc bấm thì lặng im. Đề xuất và sổ chung một vùng danh sách (công tắc hàng tiêu đề) vì phần
danh sách của bảng chỉ cao 68 px ở 1440×920; công tắc theo danh sách còn dòng, người dùng chọn sổ thì giữ cho tới khi
một danh sách rỗng. Chip D7 ("đã hoàn tác, bin còn rung") là một câu thay dòng trạng thái 8 giây; `HOÀN TÁC HẾT AI` chỉ
báo số mục đã hoàn tác. Sổ chỉ đổi trạng thái khi `AiApplyLedger::refresh()` (mỗi tick giám sát) thấy notch đã dời:
`HOÀN TÁC` trên một dòng `đã bị thay` biến mất cùng nhịp.

**Đánh dấu.** Notch đã đổi qua `ÁP DỤNG`: `placedBy` giữ nguyên, `lastChangedBy = Llm` → cột `BY` `D>A`, chữ `A` + ô vuông
trên biểu đồ; sau hoàn tác `lastChangedBy = Human` → `D>H`, mất ô vuông.

**Tự lái của LLM (lane L3c — có từ bản 1.9.0 alpha; mức ra: như L3b nhưng không cần bấm).** `kLlmAiCeiling = Act` (trần mạng nơ-ron vẫn `Shadow`). Cửa vẫn là một: nguồn `Autonomous` không còn là tham số của cửa công khai. `AiSupervisor::applyShownProposal(id)` là cửa của người (HumanClick); vòng tự áp dụng trong `onResult` gọi phương thức riêng `applyImpl(id, Autonomous)` (đúng một chỗ), nên một cửa thứ hai **không biên dịch được**; `applyAutonomousForTest` là chỗ cắm của test (test cấu trúc cấm nó ở `src/`, và quét thêm ép kiểu / dựng giá trị `AiApplySource`). `validateApply` có khối chỉ-cho-Autonomous theo thứ tự: notch cấm (`notch_off_limits`) → đã hành động trong lượt (`notch_acted_this_turn`) → (đào: `too_many_deepens_in_turn`, `notch_deepen_too_soon` | giữ: `too_many_holds_in_turn`, `notch_hold_budget_spent`) → cửa sổ trượt (`rolling_limit_reached`). Hằng số (`AiAction.h`) là NGUỒN DUY NHẤT của mọi con số: bộ kiểm, câu tiếng Việt cố định của bảng (định dạng từ hằng số), tệp trạng thái gửi sidecar (`limits`), và lời nhắc của sidecar (đọc `limits`). Bảng: 2 đào / 2 giữ / 2 nhả mỗi lượt (lượt nhả thứ hai không tới được: khoảng 120 s toàn app và một lượt nhả mỗi slot chặn trước), 1 hành động / notch / lượt, 6 hành động / 10 phút, 5 phút giữa hai lần đào, **2 lần giữ / notch / 60 phút**, 10 phút cấm sau hoàn tác của người, cầu dao hoàn tác 3 / 10 phút, 3 lượt hỏng liên tiếp. Các bộ đếm sống trong chính sổ, tách khỏi `entries_` (cắt ở 64 mục), và các giới hạn theo từng notch (khoảng cách đào, cấm sau hoàn tác, ngân sách giữ) khoá theo **(slot, bin ±1), không phân biệt làn** (D21.2: ở slot LINKED, notch trái và phải cùng tần số là một notch với người vận hành) chứ không theo nid (`bin` lấy từ `binHz` của bộ phân tích); dấu khoá mang tần số SỐNG của notch lúc áp dụng (đọc từ controller dưới khoá của nó), không phải `expect_hz` do model ghi (D21.5). Một lượt một hành động mỗi notch vẫn theo nid. Cầu dao: `noteWorldEvent(AiDemotion)` hạ nếu chế độ hiệu lực là Act. `aiDemotionIsSticky`: chỉ phán đoán (3 lượt hỏng, 3 hoàn tác) đặt `actLocked_` cả phiên; các nguyên nhân hoàn cảnh (rời AUTO / đo, khởi động lại thiết bị, nạp preset, CLEAR ALL, mất khoá / đồng ý / đổi cấu hình) hạ mà không khoá. Bộ đếm hoàn tác tính ở MỌI chế độ (D21.1): hoàn tác thứ ba của một mục tự áp dụng trong 10 phút đặt `actLocked_` ngay cả khi lúc đó chế độ hiệu lực không phải Act (đã bấm BYPASS / `GỢI Ý` trước khi `HOÀN TÁC HẾT AI`), và `setRequestedMode(Act)` xoá thông báo cũ. `demoteAct` KHÔNG xoá `consecutiveFailures_`. Lưới trạng thái trong `tick()` và đầu `onResult()` (engine khác AUTO hay đang đo → hạ). **Cổng chọn `TỰ LÁI` nằm ở `MainComponent`** (`actBlockNow()`): thiếu khoá / địa chỉ máy chủ / đồng ý → `NeedsKeyAndConsent` / `NeedsServerAndConsent`; máy chủ `http://` không phải loopback (`isActBaseUrlAllowed`; Suggest / ask vẫn dùng `isValidCopilotBaseUrl`) → `NeedsHttps`; không ở AUTO / đang đo / chờ xác nhận soundcheck → `NeedsAuto`; chọn lúc đó bị từ chối ngay (không hạ, không khoá). Đổi nhà cung cấp / model / địa chỉ lúc đang ở Act → `noteCredentialsMayHaveChanged` hạ (`CredentialsLost`) dù cấu hình mới dùng được. `copilotUsable()` (DPAPI) chỉ đọc sau sự kiện thông tin xác thực, không theo đồng hồ. Tệp trạng thái (schema 2) chỉ ở Act mới có `limits` (14 khoá) và `deepen_locked_s` / `off_limits_s` / `holds_left` mỗi notch (cả ba hoặc không); sidecar `copilot.py` kiểm chặt, **và lời nhắc / mô tả công cụ ở Suggest giữ nguyên từng byte so với `origin/main`** (phần Act chỉ thêm khi `ai_mode == act`, số lấy từ `limits`); bản đóng băng cũ sẽ từ chối tệp Act, nên phải dựng lại exe. GUI: `CopilotPanel` có bước xác nhận đồng bộ ngay trong bảng (`setAiMode` cùng chế độ KHÔNG gỡ câu hỏi: đồng hồ giao diện gọi nó mỗi 200 ms), nhãn `AI` / `BẠN`, nhãn `AI TỰ LÁI` chỉ-đọc ở `DumbView`; mỗi `AiDemotion` / `AiRefusal` / `ActBlock` có một câu cố định (test duyệt từng enumerator và kiểm số lấy từ hằng số). Test: `LlmAct.*` (33, gồm test thuộc tính 5000 lượt trên tap sống có cả lượt tự động lẫn thủ công, bước đồng hồ thay đổi, trần di động) và `LlmActConsole.*` (xác nhận sống qua đồng hồ giao diện, một lượt tự áp dụng, hoàn tác).

## 8. Trạng thái & kiểm chứng (07/09/2026, v1.2.0 — đã hiện thực, qua gate ctest 547/547, đã đóng gói alpha)

**1.4.1: đã đóng gói alpha 2026-11-09 từ `main` `7408f73`, gate ctest 847/847 — detector nghe riêng từng làn (PR #43) và sửa một slot chỉ đặt lại slot đó (PR #44); 0 dB ở mọi ngõ ra. Chi tiết: `docs/release-notes/1.4.1-alpha.md`.**

**1.4.0 (lane U + sửa lỗi review/audit 20/10–09/11/2026): đã đóng gói alpha 2026-11-09 từ `main` `2628cdf`, gate ctest 833/833; chưa nghe thử trên rig (owner quyết định đóng gói trước). Chi tiết: `docs/release-notes/1.4.0-alpha.md`.**

**1.3.0 (lane M — soundcheck đo chủ động): đã hiện thực trên nhánh `feat/lane-m-active-soundcheck` (`a6be099..17f5225`, 34 commit, 11 task SDD + fix rounds, suite **712/712**); đã merge và đóng gói alpha 2026-09-17 (`AZSoundtech-Handsfree-Setup-1.3.0.exe`, gate 714/714). Đoạn dưới là trạng thái lúc viết, trước khi phát hành.** Release bị chặn tới khi owner duyệt **9 mục cũ** (spec header: mức phát −20 dBFS, im cả kênh ngõ ra ~72 s, đề xuất-hay-tự-đặt, bộ tự hủy, nút `ĐO` riêng, bất đối xứng preset, `kResultsTimeoutMs`, `ClearReason::SoundcheckReplace`, `SnapshotNotch::origin`) cộng **6 mục điều phối tự chốt trong lúc triển khai** (sổ quyết định Q18–Q23) và **một lần nghe trên rig thật** — đường `ÁP DỤNG` không tới được trong headless, nên lần `ÁP DỤNG` thật đầu tiên trong đời tính năng này sẽ xảy ra trên một dàn thật, ở âm lượng thấp. Chi tiết: §3.7 bên trên, spec `docs/superpowers/specs/2026-09-15-active-soundcheck-design.md` (rev 5, §9 ghi mọi sai lệch khi triển khai).

Bản **1.2.0** hạ cánh lane G (gain-aware notch): thang độ sâu theo nhu cầu,
nhả dần từng bậc, nhớ phòng 5 phút, đóng băng nhả theo RING RISK, ramp độ sâu
10 ms trong `Biquad`, sự kiện `notch_retune` trong log.

- Suite: **547/547 test pass** (ctest Release, MSVC) sau fix wave final review
  của lane G (`63c1759`) — +93 so với 1.1.3 (454). Bốn bậc thang đo được đúng
  `−6 / −12 / −18 / −24 dB` tại f0 (sai số ±0,5 dB). Đã đóng gói alpha 2026-09-07
  (`AZSoundtech-Handsfree-Setup-1.2.0.exe`, gate 547/547).
- Bản 1.1.3 trước đó nối dữ liệu thật cho chip RING RISK (lane R, 454/454).

Bản 1.1.2 thêm vòng dữ liệu (lane D): nút GOOD/FALSE, log session JSONL,
`tools/logstats.py`.

- Suite lúc đó: **432/432 test pass** (ctest Release, MSVC, CI GitHub
  Actions xanh) — +30 test so với 1.1.1 (402): `SessionLogger` (start/stop,
  cap hàng đợi, `LogDoesNotMutateTheCallersVar`, đường dẫn không tạo được thư
  mục là no-op), sự kiện `notch_set`/`notch_clear`/`verdict` qua outbox ngoài
  `modelMutex_`, nút GOOD/FALSE trên `NotchListPanel`, và `logstats_fixture`
  chạy `tools/logstats.py` dưới ctest.
- Mỗi test ghi rõ **thay đổi production nào làm nó đỏ**; nhiều test được xác
  minh bằng mutation thật (sửa production → đỏ đúng test dự đoán → hoàn tác).
- DSP spine (Tasks 12–15), bridge, routing 8 slot, presets, installer, và
  GUI console rebuild ("Sodium Rack": ModeRail · StatusBadge · SlotTabs ·
  SlotPanel · TuningPanel · DeviceDrawer · SpectrumView · NotchListPanel),
  **chuỗi preset trọn vẹn** (installer ship presets → seed first-run → nút
  LOAD/SAVE), **phát hiện theo làn** (lane S), và **vòng dữ liệu** (lane D:
  nút GOOD/FALSE ghi nhãn, log session JSONL không audio, `tools/logstats.py`
  tóm tắt) — đã hạ cánh. Bản 1.1.x thêm: mỗi làn của slot stereo tự dò và tự
  đặt notch (INDEP mặc định), có nút LINK mỗi slot, cột LANE trong bảng ACTIVE
  NOTCHES và bộ chọn làn L/R trên analyser; preset lưu/nạp được cả `lane` lẫn
  `linked`. Còn mở: code signing (Task 31, chờ EV cert), integration testing
  với phần cứng thật (Task 32), sweep `laneAsymmetryBonus` (lane T), lane C
  (huấn luyện model thật, chờ ≥ 300 verdict từ ≥ 3 session; bản chạy bóng chưa huấn luyện
  đã có từ lane C1b), và quyết định owner còn treo
  cho lane S: có nên chặn `riseReferenceMs` cho làn vừa quay lại sau khi slot
  widen 1→2 hay không (amendment A-9 bị rút khỏi lane D khi review — xem
  `.superpowers/sdd/2026-09-05-data-loop/progress.md`, "Task 3: CONTROLLER
  RULING").
