# Cải tiến goodput giao tiếp GPIO trên ESP32

## 1. Kết quả và phiên bản tích hợp

Bản cải tiến phát triển từ driver tại commit `e779811` của nhóm, với báo cáo và bàn giao tại `2b93342`. Vẫn sử dụng GPIO DATA và CLK/ACK, hai chế độ DDR và Burst, hai task trên hai nhân của một ESP32-WROOM-32.

Kết quả thực nghiệm tốt nhất đã ghi nhận trong quá trình phát triển là **4.173.154 bit/s (4,173 Mbps)** với Burst, payload 508 byte, 64 frame, không gửi lại và RX khớp đủ dữ liệu.

Bản tích hợp vào repo sử dụng cấu hình ưu tiên đã tìm được ở F2.

| Thông số | Giá trị |
| --- | ---: |
| Tần số CPU | 240 MHz |
| Payload demo | 508 byte |
| Số frame demo | 64 |
| Chu kỳ CPU/bit Burst ưu tiên | 42 |
| Khoảng nghỉ giữa các byte (gap) | 16 chu kỳ |
| Pha lấy mẫu ưu tiên (phase) | −14 chu kỳ |
| Số byte mỗi khối Burst | 128 |
| Kiểm tra trước khi dùng Burst | 24 khung dài 508 byte |

**Chương trình tích hợp chỉ chạy một lượt benchmark dữ liệu ứng dụng sau hiệu chuẩn.** Cấu hình 42/16/−14 được thử trước để tránh quét lại toàn bộ 13 cấu hình như phiên bản F2 thử nghiệm. Nếu kiểm tra không đạt, driver tự tìm pha ở cùng tốc độ rồi giảm tốc theo bảng dự phòng. DDR vẫn sử dụng được nếu Burst không đạt.

Số đo 4,173 Mbps đến từ F2 trước khi tích hợp. Bản tích hợp đã rút gọn quy trình khởi động và đã được xác nhận nạp, chạy thành công trên bo. Chưa lưu log goodput và thời gian hiệu chuẩn riêng của lần chạy bản tích hợp.

## 2. Cấu trúc phần cứng và mã nguồn

| Dây | Chân phát | Chân nhận | Chức năng |
| --- | --- | --- | --- |
| DATA | GPIO4, Core 0 | GPIO19, Core 1 | START, lệnh điều khiển, header, payload, CRC |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0 | READY, nhịp DDR, sẵn sàng chuyển khối và ACK |

Hai dây ở mức cao khi rảnh. Core 0 phát DATA, Core 1 phát CLK/ACK. Không đổi chiều dây. Việc trao đổi dữ liệu, lệnh hiệu chuẩn và phản hồi diễn ra qua GPIO. Thông báo task chỉ phục vụ khởi tạo và đánh thức RX.

| File | Thay đổi |
| --- | --- |
| [main/main.c](main/main.c) | Demo 64 frame × 508 byte, nhiều mẫu nhị phân, đối chiếu từng byte tại RX, một lượt đo sau hiệu chuẩn |
| [main/CMakeLists.txt](main/CMakeLists.txt) | Thêm phụ thuộc riêng `esp_timer` để đo thời gian toàn phiên |
| [gpio_phy.c](components/gpio_link/gpio_phy.c) | Tối ưu vòng DDR, lịch Burst theo CCOUNT, pha lấy mẫu, chia khối, READY, timeout và thống kê lỗi |
| [gpio_phy.h](components/gpio_link/gpio_phy.h) | Giới hạn Burst, cấu hình period/gap/phase, kích thước khung điều khiển và khai báo hàm nội bộ |
| [gpio_link.c](components/gpio_link/gpio_link.c) | Hiệu chuẩn, lựa chọn cấu hình, kiểm tra CRC và gói thử, fallback DDR, chống giao trùng |
| [gpio_link.h](components/gpio_link/include/gpio_link.h) | API hiệu chuẩn `gpio_link_calibrate_burst()` và trường thống kê `used_burst` |

Giữ API `gpio_link_driver_install()`, `gpio_link_write()`, `gpio_link_read()` và `gpio_link_get_tx_stats()`. Ứng dụng có thể truyền dữ liệu nhị phân chứa byte 0. Driver tiếp tục nhận payload từ 1 đến 2048 byte qua DDR, Burst hỗ trợ tối đa 508 byte. Hàm đọc giữ phần còn lại nếu capacity nhỏ hơn payload của khung.

## 3. Quá trình cải tiến

### 3.1. A — Chọn payload DDR

Bản ban đầu gửi 79 byte mỗi lần khởi động. Thử payload 126 byte để tận dụng header ngắn và tránh khoảng nghỉ giữa các nhóm 128 byte.

Khung 126 byte có 1 byte header và 1 byte CRC-8, tổng cộng đúng 128 byte. Nếu dùng payload 127 byte, tổng khung là 129 byte, phải chèn thêm một khoảng nghỉ 64 µs trong DDR.

Kết quả một khung 126 byte là 465 µs, retry = 0, goodput 2,167741 Mbps. Bước này chỉ thay mẫu dữ liệu demo.

### 3.2. B — Giảm khoảng chờ lấy mẫu DDR

RX tạo một cạnh CLK để yêu cầu một bit, đợi TX cập nhật DATA rồi đọc GPIO. Với CPU 240 MHz, code chuyển CLK mục tiêu sang thời gian chờ theo công thức:

```c
bit_cycles[i] = (ticks_per_us * 1000000 + hz) / (2 * hz);
```

Thử 50, 46, 42, 38 và 40 chu kỳ. Mốc 38 chu kỳ có retry trong hai lần thử, 46 và 42 từng thành công ở bản DDR chưa tối ưu. Sau khi thay đổi vòng lặp C, 46 chu kỳ lại có retry. Khoảng chờ an toàn phụ thuộc cả thời gian TX phản ứng, RX đọc thanh ghi và đường truyền.

Bản cuối giữ DDR ở bảng CLK mục tiêu của nhóm, `{2400000, 2000000, 1500000, 750000, 375000}` tương ứng các khoảng chờ 50, 60, 80, 160 và 320 chu kỳ. Tần số CLK thực tế còn phụ thuộc các lệnh trong vòng lặp.

### 3.3. C — Tối ưu vòng lặp DDR

Tách vòng phát và nhận DDR thành `send_ddr()` và `receive_ddr()` trong `gpio_phy.c`. Dùng `IRAM_ATTR`, thuộc tính tối ưu O2 và `#pragma GCC unroll 8` để giảm chi phí điều khiển vòng lặp tám bit.

Các bước thử được thực hiện độc lập.

| Bước | Thay đổi | Goodput báo lại (Mbps) |
| --- | --- | ---: |
| C1 | O2 phía TX | 2,11 |
| C2 | Thêm O2 phía RX | 2,25 |
| C3a | Thêm unroll phía TX | 2,28 |
| C3b | Thêm unroll phía RX | 2,349650 |

Chốt C3b với 50 chu kỳ, 126 byte, 429 µs, không retry. Vẫn giữ timeout phát theo byte, bit thấp trước và khoảng nghỉ 64 µs sau mỗi 128 byte DDR để phục vụ ngắt.

### 3.4. D — Hiệu chuẩn Burst

Burst gốc chỉ hỗ trợ 1–16 byte, đặt một bit lên DATA theo lịch 52 chu kỳ CPU/bit, với khoảng nghỉ 48 chu kỳ sau byte. RX biết thời điểm đọc bằng cạnh xuống đầu đoạn. Do độ trễ đọc ghi GPIO và phát hiện cạnh, hai nhân có thể lệch mốc lấy mẫu dù cùng tần số.

Cải tiến sử dụng mốc thời gian CCOUNT, thử nhiều pha trên dây và chọn giữa vùng đọc ổn định. Cả TX và RX áp dụng O2, unroll trong vòng lặp Burst. Gói thử có 0x55, 0xAA, 0x00, 0xFF và các mẫu biến đổi; RX kiểm tra CRC, sau đó so từng byte với mẫu độc lập.

Kết quả D ở 16 byte đạt 2,198014 Mbps bằng Burst, so với 1,724631 Mbps bằng DDR trong cùng phép đo 64 frame. Cả hai đều không retry và RX khớp dữ liệu. Vùng pha tìm được ở lần đo D là −24 đến +12, chọn −8.

Các phép đọc/ghi thanh ghi riêng lẻ 256 lần tiêu tốn khoảng 12 chu kỳ CPU mỗi thao tác ở lần đo. Đây là kết quả vi chuẩn khi đường truyền rảnh; chi phí vòng lặp đầy đủ còn có lệnh kiểm thời gian và truy cập đồng thời trên hai nhân.

### 3.5. E — Mở rộng Burst

Mở rộng Burst từ 16 lên 126 byte với header ngắn. Tiếp tục hỗ trợ header dài và Burst tối đa 508 byte. Khung 508 byte gồm 3 byte header, 508 byte payload, 1 byte CRC-8, tổng cộng 512 byte.

Chia khung thành bốn khối 128 byte. RX dùng lại bộ đệm mẫu `uint32_t samples[128][8]` trong `receive_burst()`, chiếm 4096 byte. Sau mỗi khối, RX giải mã rồi xác nhận READY để TX phát mốc đồng bộ của khối tiếp theo. Việc chia khối giảm thời gian liên tục bị che ngắt và giới hạn bộ nhớ mẫu.

Khung dài làm RX mất thêm thời gian giải mã và kiểm tra. Các lần thử đầu tiên nhận được nhiều gói hiệu chuẩn hợp lệ ở RX nhưng TX không xác nhận ACK. Sau khi tối ưu `verify_training()` bằng O2 và tăng thời gian polling ACK Burst dài lên 300 µs, timeout tổng lên 500 µs, hiệu chuẩn và truyền dữ liệu 508 byte thành công. Tăng timeout là tăng thời gian chờ tối đa; ACK đến sớm vẫn được xử lý ngay.

Kết quả E 126 byte đạt 2,978118 Mbps. E 508 byte đạt 2,979472 Mbps. Phần tăng kích thước khung chưa tạo mức tăng lớn vì còn chi phí giải mã và READY giữa các khối.

### 3.6. F và F2 — Tối ưu Burst và tìm period ổn định

Các tham số Burst được truyền cho RX trong khung điều khiển DDR có CRC. TX và RX lưu cấu hình riêng rồi sử dụng lịch tuyệt đối của từng nhân trong `send_burst()`, `receive_burst()`.

Các cải tiến:

- Đưa period và gap vào cấu hình có thể hiệu chuẩn thay vì hằng số cố định 52/48.
- Tách `decode_block()`, unroll giải mã 8 mẫu, dùng mask DATA đã tính trước ở F2 để giảm công việc giữa các khối.
- Thử giảm khoảng nghỉ byte từ 48 xuống 16, 8 và 0 chu kỳ.
- Thử giảm period đến các mốc nhỏ hơn. F thử 10 cấu hình; F2 thử 13 cấu hình, dò pha mỗi 2 chu kỳ từ −96 đến +64.
- F2 xác nhận 24 khung dài liên tiếp, yêu cầu đủ 24 ACK, thống kê lỗi TX và RX theo cấu hình.
- Giữ các mốc đã kiểm chứng để có thể lùi tốc, thay vì dùng một mức nhanh cố định.

Các cấu hình F2 đã vượt qua xác nhận 24/24 khung dài:

| Period (chu kỳ/bit) | Gap (chu kỳ/byte) | Phase (chu kỳ) | Goodput trong gói xác nhận (Mbps) |
| ---: | ---: | ---: | ---: |
| 52 | 48 | −6 | 3,183082 |
| 52 | 16 | −10 | 3,364934 |
| 48 | 16 | −12 | 3,566085 |
| 44 | 16 | −16 | 3,793403 |
| **42** | **16** | **−14** | **3,917580** |

Các mốc 44/8, 44/0, 42/8, 42/0, 40/16, 40/8, 36/16 và 32/16 chưa đạt tiêu chí xác nhận. Ở 32/16, RX ghi nhận 324 lần trễ trong các gói thăm dò, cho thấy vòng lấy mẫu hiện tại không đáp ứng tốc độ đó.

Bản F đạt 4,039196 Mbps ở period 44, gap 16. Bản F2 đạt 4,173154 Mbps ở period 42, gap 16. Đây là goodput của dữ liệu ứng dụng 64 frame, cao hơn số đo gói kiểm tra do mức chi phí xử lý gói thử khác với dữ liệu ứng dụng.

## 4. Giao thức sau cải tiến

### 4.1. Khung dữ liệu ứng dụng

```text
[Header 1 hoặc 3 byte][Payload][CRC-8 1 byte]
```

- Bit cao byte đầu chứa SEQ, bảy bit thấp chứa độ dài 1–127.
- Khi độ dài ở byte đầu bằng 0, hai byte tiếp theo chứa độ dài mở rộng theo thứ tự little-endian.
- CRC-8 tính bằng `esp_rom_crc8_le(0, ...)` trên header và payload.
- DDR nhận 1–2048 byte, Burst nhận 1–508 byte nếu cấu hình Burst đã được kiểm tra.
- TX giữ nguyên SEQ khi gửi lại; RX ACK lại khung trùng và không giao payload lần hai.

### 4.2. Khung điều khiển hiệu chuẩn

Dùng mã độ dài mở rộng bằng 0, vốn không phải độ dài của dữ liệu ứng dụng. Khung điều khiển gồm 8 byte.

| Byte | Ý nghĩa |
| ---: | --- |
| 0 | SEQ điều khiển, 7 bit độ dài bằng 0 |
| 1–2 | Độ dài mở rộng bằng 0 |
| 3 | Lệnh |
| 4 | phase − BURST_PHASE_MIN |
| 5 | period |
| 6 | gap |
| 7 | CRC-8 trên 7 byte trước |

| Lệnh | Giá trị | Chức năng |
| --- | ---: | --- |
| TRY_PHASE | 1 | Thiết lập cấu hình để thử gói 16 byte |
| COMMIT_PHASE | 2 | Kết thúc chế độ thử và áp dụng cấu hình |
| VERIFY_PHASE | 3 | Thiết lập cấu hình để thử gói 508 byte |

TX gửi khung điều khiển bằng DDR, RX kiểm CRC và giới hạn tham số rồi áp dụng cấu hình và trả ACK. TX chỉ áp dụng thông số của mình sau khi được ACK. Khung điều khiển và gói thử dùng SEQ riêng cho xác nhận, không làm thay đổi SEQ dữ liệu ứng dụng.

### 4.3. Trình tự Burst

1. TX kéo DATA thấp báo START; RX kéo CLK thấp báo READY.
2. TX đưa DATA lên cao; RX đưa CLK lên cao.
3. TX phát cạnh xuống DATA để báo sử dụng Burst. RX ghi nhận timestamp `sync` bằng CCOUNT.
4. TX bắt đầu phát theo deadline. RX đặt deadline đầu tại `sync + SYNC_CYCLES + phase`, sau đó cộng period cho từng bit và gap sau từng byte. `SYNC_CYCLES = 480`; bổ sung khoảng chờ giải mã header.
5. Với khung dài, mỗi khối chứa tối đa 128 byte. TX giữ bit cuối đủ thời gian, đưa DATA lên cao. RX giải mã khối đã nhận rồi kéo CLK thấp báo READY.
6. TX kiểm tra READY còn thấp sau 4 µs, kéo DATA thấp xác nhận. RX đưa CLK lên cao. TX đưa DATA lên cao, giữ khoảng 2 µs rồi phát cạnh xuống làm mốc mới.
7. Sau khối cuối, RX kiểm CRC toàn khung và xác nhận SEQ. Xung ACK Burst là 1 µs cho SEQ=0, 2 µs cho SEQ=1. DDR sử dụng 2 và 4 µs. Dung sai đo ACK ±0,5 µs.

READY giữa các khối được giữ thấp tới khi thấy DATA phản hồi. Kiểm tra READY kéo dài giúp phân biệt với ACK ngắn cuối khung. Dữ liệu được giao ở RX sau khi kiểm tra toàn bộ khung hợp lệ.

### 4.4. Thích nghi và phục hồi

- Khi khởi tạo, TX ưu tiên 42/16/−14, nhưng vẫn phải xác nhận 24 gói dài đúng trước khi dùng cấu hình.
- Nếu không đạt, dò pha và xác nhận lần lượt 42/16, 44/16, 48/16, 52/16, 52/48. Dừng tại cấu hình đầu tiên vượt qua phép thử. Nếu tất cả thất bại, dùng DDR.
- Nếu Burst thất bại khi gửi dữ liệu ứng dụng, TX gửi lại cùng SEQ ở DDR. Chờ 8 frame thành công ngay lần đầu trước khi thử Burst lại. Sau ba lần Burst thất bại chưa được bù bằng một lần Burst thành công, cấu hình được đánh dấu chưa hiệu chuẩn và chương trình có thể hiệu chuẩn lại sau thời gian chờ.
- Nếu chưa tìm được cấu hình Burst phù hợp, duy trì DDR và tự thử lại khi bộ đếm chờ hết.
- DDR giảm mức CLK khi RX nhận lỗi, tăng lại sau 8 khung mới hợp lệ liên tiếp.
- Timeout START/READY, mất cạnh, ACK sai, CRC sai hoặc trễ Burst dẫn tới bỏ khung hay gửi lại. RX đưa CLK về cao và đợi bỏ phần Burst hỏng trước khi chờ START mới; TX giữ khoảng nghỉ khi phải gửi lại Burst.
- Lỗi kéo dài làm TX nhường CPU giữa các lần thử. Không yêu cầu nhập trước chiều dài dây.

Điều này mô tả cơ chế trong mã hiện tại. Khả năng phục hồi khi rút dây và nối lại cần được kiểm chứng trên bo với bản tích hợp.

## 5. Cách đo goodput và đọc kết quả

```text
goodput (bit/s) = tổng payload byte nhận đúng, duy nhất × 8 × 1.000.000 / elapsed_us
```

Tại `main.c`, mốc đầu được lấy trước khi tạo dữ liệu frame đầu tiên, mốc cuối sau khi TX nhận ACK cuối. Khoảng đo bao gồm chuẩn bị dữ liệu và khung, bắt tay, truyền, CRC, ACK, gửi lại, thời gian giữa các frame và việc hiệu chuẩn lại nếu xảy ra trong phiên. Hiệu chuẩn khởi động diễn ra trước mốc đầu, có thời gian riêng trong `CAL DONE`.

`link_us` là tổng thời gian bên trong các lần gọi hàm ghi, từ sau khi chuẩn bị khung tới ACK cuối của từng lần ghi, kể cả gửi lại. Dùng `elapsed_us` để tính goodput toàn phiên. Không tính byte header, CRC, gói thử, bản trùng vào lượng dữ liệu hữu ích.

Kết quả F2 trên bo trước tích hợp:

```text
CAL DONE mode=BURST period=42 gap=16 phase=-14 max_payload=508 elapsed_us=16639944
BENCHMARK PASS run=2 payload_bytes=32512 elapsed_us=62326 link_us=59379 retries=0 burst_frames=64 ddr_frames=0 goodput=4173154 bit/s
RX CHECK PASS run=2 frames=64 mismatches=0
```

32512 × 8 × 1.000.000 / 62326 ≈ 4.173.154 bit/s.

Period 42 chu kỳ tương ứng 175 ns/bit, tốc độ bit danh định 5,714 Mbps trước khoảng nghỉ và chi phí giao thức. Gap 16 chu kỳ tương ứng 66,7 ns sau mỗi byte. Goodput thực thấp hơn vì header, CRC, khoảng nghỉ, đồng bộ khối và ACK.

| Giai đoạn | Payload/frame | Goodput (Mbps) | Phép đo |
| --- | ---: | ---: | --- |
| Bản nhóm e779811 | 79 | 2,164383 | Một khung, 5 reset theo báo cáo |
| A | 126 | 2,167741 | Một khung DDR |
| C3b | 126 | 2,349650 | Một khung DDR |
| D | 16 | 2,198014 | 64 khung Burst |
| E | 126 | 2,978118 | 64 khung Burst |
| E (508 byte) | 508 | 2,979472 | 64 khung Burst |
| F | 508 | 4,039196 | 64 khung Burst |
| F2 | 508 | **4,173154** | 64 khung Burst, không retry, RX khớp dữ liệu |

F2 tăng khoảng 3,32% so với F với cùng kích thước và cách đo. So với E 508 byte, mức tăng khoảng 40,07%. Mức tăng khoảng 92,5% so với A phản ánh thay đổi kết hợp của giao thức và payload, hai phép đo có phạm vi thời gian và kích thước khác nhau.

Thời gian hiệu chuẩn F2 đầy đủ là 16,64 giây. Bản tích hợp giảm công việc khởi động bằng cách xác nhận trực tiếp cấu hình ưu tiên. Bản tích hợp đã chạy thành công theo xác nhận của người thử. Chưa lưu số đo thời gian khởi động và goodput của lần chạy này.

## 6. Hướng dẫn chạy bản tích hợp

1. Dùng một ESP32-WROOM-32, nối GPIO4–GPIO19 và GPIO18–GPIO5.
2. Mở toàn bộ repo trong ESP-IDF (target `esp32`, hai nhân, CPU 240 MHz). Kiểm tra sdkconfig nếu dùng cấu hình cũ. Bản cải tiến đã build trên ESP-IDF 5.5.5.
3. Chọn đúng cổng COM của bo. Build, Flash, Monitor bằng extension ESP-IDF hoặc các lệnh sau.

```powershell
idf.py build
idf.py -p COM22 flash
idf.py -p COM22 monitor
```

Thay COM22 bằng cổng thực tế. Xem log ở 115200 baud. Nhấn EN nếu cần chạy lại.

Chương trình tự chạy hiệu chuẩn rồi **một lượt benchmark 64 × 508 byte**. Khi ưu tiên thành công, sẽ có một dòng `PREFERRED ... pass=24/24`, sau đó `CAL DONE` và một cặp dòng `BENCHMARK PASS`, `RX CHECK PASS` cùng run. Nếu cấu hình ưu tiên không phù hợp, sẽ có log dò pha và giảm tốc trước benchmark.

Đọc kết quả:

| Log | Ý nghĩa |
| --- | --- |
| `PREFERRED ... pass=24/24` | Cấu hình ưu tiên vượt qua kiểm tra trên dây hiện tại |
| `CAL DONE mode=BURST period=42 gap=16 phase=-14` | Burst đang được dùng với cấu hình ưu tiên |
| `CAL DONE mode=DDR` | Chưa có cấu hình Burst phù hợp, driver vẫn dùng DDR |
| `burst_frames=64 ddr_frames=0 retries=0` | Tất cả frame demo được ACK ở Burst ngay lần đầu |
| `RX CHECK PASS ... mismatches=0` | RX đối chiếu dữ liệu thành công |
| `goodput=` | Goodput toàn phiên theo bit/s |
| `tx_late`, `late`, `crc`, `ack_timeout`, `ack_width` | Phân loại các lỗi trong quá trình hiệu chuẩn |

Lỗi ở các gói thử pha không được tính là frame dữ liệu ứng dụng bị mất. Nếu benchmark có fallback hay retry, vẫn tính thời gian đó vào goodput. Khi RX CHECK FAIL, không công bố tốc độ của lượt đó như kết quả truyền đúng.

Nếu ứng dụng thay demo bằng mã khác, RX gọi `gpio_link_driver_install()` trước khi báo TX sẵn sàng. TX gọi `gpio_link_calibrate_burst()` trước khi gửi nếu muốn dùng Burst, sau đó dùng `gpio_link_write()` như API cũ. Giữ giới hạn payload và đọc đủ phần dữ liệu ở phía RX. Nếu không gọi hiệu chuẩn hoặc tắt `enable_burst`, có thể sử dụng DDR.

## 7. Kiểm chứng và phần cần bổ sung

Bản F2 thử nghiệm đã build bằng ESP-IDF 5.5.5, các phép thử phần mềm về chọn cấu hình, CRC, phân đoạn, đọc từng phần, timeout và fallback đã được thực hiện trong quá trình phát triển. Kết quả 4,173154 Mbps là đo trên bo thật của F2.

Bản tích hợp giữ nguyên các vòng truyền/nhận đã được thử, điều chỉnh lựa chọn cấu hình ban đầu và bỏ lượt benchmark DDR đối chứng. Build bằng ESP-IDF 5.5.5 thành công. Phép thử logic đã xác nhận đường khởi động ưu tiên không cần quét pha, chuyển sang Burst chậm hơn khi cấu hình ưu tiên thất bại, fallback DDR, tách gói hiệu chuẩn và đọc từng phần 508 byte. Bản tích hợp đã được xác nhận chạy thành công trên bo; cần lưu log số đo cụ thể và kiểm tra thêm các điều kiện đường truyền.

Trước buổi demo, nhóm cần thực hiện thêm:

- Đo lặp nhiều lần với dây ngắn và các chiều dài dây khác nhau, ghi rõ độ dài từng dây.
- Kiểm tra tự hạ tốc và tăng tốc sau lỗi, ngắt riêng DATA và CLK rồi nối lại trong cùng phiên.
- Kiểm tra mất ACK, gửi lại cùng SEQ và không giao trùng.
- Thử các độ dài sát ranh giới header và khối, gồm 1, 16, 126, 127, 128, 508, 509 và 2048 byte. Với 509–2048 byte, sử dụng DDR.
- Kiểm tra độ trễ khởi động mới, xác nhận số frame và goodput sau hiệu chuẩn.
- Ghi đủ phiên bản ESP-IDF, cấu hình clock, log và cả lượt thất bại. Sử dụng kết quả thực nghiệm của nhóm trong báo cáo.

Không tiếp tục giảm period dưới ngưỡng đã kiểm chứng tại thời điểm bàn giao. Việc tối ưu sâu hơn vòng lấy mẫu, chẳng hạn thay đổi cách lưu mẫu trong thời gian bit hoặc sử dụng Assembly Xtensa, cần thử nghiệm riêng và có thể ảnh hưởng độ ổn định. Cấu hình ưu tiên 42/16/−14 cùng các mức dự phòng giữ phần tối ưu goodput trong phạm vi giao thức hiện có.
