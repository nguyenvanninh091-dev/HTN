# Báo cáo thiết kế giao tiếp GPIO giữa hai nhân ESP32

## 1. Mô tả bài toán

Thiết kế và triển khai một giao diện truyền thông giữa task phát (TX) và task nhận (RX) chạy trên hai nhân CPU của cùng một bo ESP32. Tín hiệu đi qua các dây nối vật lý giữa những chân GPIO trên bo. Đề bài đặt ra hai mục tiêu. [Đề bài](README.md)

- **Goodput cao.** Tăng số byte dữ liệu ứng dụng được nhận chính xác trong một đơn vị thời gian. Khung phải giữ đúng nội dung, kích thước và thứ tự byte.
- **Thích nghi với đường truyền.** Tự điều chỉnh khi điều kiện vật lý thay đổi, đặc biệt là chiều dài dây, và tiếp tục truyền khi kết nối được khôi phục.

## 2. Ràng buộc thiết kế

- Dùng một bo ESP32-WROOM-32 và ESP-IDF.
- TX chạy trên Core 0, RX chạy trên Core 1.
- Dùng tối đa hai dây tín hiệu và nối trực tiếp giữa các chân GPIO, không thêm IC hoặc linh kiện điện tử ngoài.
- Giao thức truyền qua GPIO và tạo xung bằng phần mềm. UART, SPI, I²C và I²S không tham gia truyền khung. UART của bo dùng riêng để xuất log ở 115200 baud.

## 3. Thiết kế giao thức

### 3.1. Kiến trúc và đấu dây

Kết nối điểm–điểm trên cùng một bo. Payload đi từ Core 0 sang Core 1. Core 1 phát nhịp lấy mẫu và phản hồi về Core 0 trên dây còn lại.

| Dây    | Chân phát    | Chân nhận    | Tín hiệu                     |
| ------- | -------------- | -------------- | ------------------------------ |
| DATA    | GPIO4, Core 0  | GPIO19, Core 1 | START và các bit của khung  |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0  | READY, nhịp đọc bit và ACK |

`app_main()` cấu hình GPIO và tạo task RX trên Core 1. Sau khi RX báo đã sẵn sàng ở mức task, `app_main()` gọi `gpio_link_write(data, length)` trên Core 0. Hai đầu vào dùng pull-up nội và hai dây ở mức cao khi rảnh. Trong vòng truyền bit, chương trình đọc hoặc ghi trực tiếp thanh ghi GPIO. [Mã nguồn](main/main.c) · [Tài liệu GPIO của Espressif](https://docs.espressif.com/projects/esp-idf/en/v6.0/esp32/api-reference/peripherals/gpio.html)

### 3.2. Biểu diễn dữ liệu và khung truyền

DATA mức thấp biểu diễn bit `0`, mức cao biểu diễn bit `1`. Mỗi byte đi từ bit 0 tới bit 7. Ứng dụng truyền con trỏ và số byte, nên payload có thể chứa cả byte `0x00`. Với chuỗi văn bản có thể dùng `strlen()`. Với dữ liệu nhị phân, truyền trực tiếp kích thước mảng.

```text
DATA     [START]       [Header        | Payload   | CRC8]
CLK/ACK         [READY] [1 nhịp CLK cho mỗi bit]        [ACK]
```

| Trường trong khung |  Kích thước | Nội dung                                                                                                                                                                                                         |
| -------------------- | -------------: | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Header               | 1 hoặc 3 byte | Bit 7 của byte đầu là `SEQ`. Với 1–127 byte payload, 7 bit thấp chứa độ dài. Với 128–2.048 byte, 7 bit thấp bằng `0` và hai byte tiếp theo chứa độ dài theo thứ tự byte thấp trước. |
| Payload              |  1–2.048 byte | Dữ liệu ứng dụng, giữ nguyên số byte, không chèn byte đệm.                                                                                                                                             |
| CRC8                 |         1 byte | Tính bằng `esp_rom_crc8_le(0, ...)` trên toàn bộ header và payload. RX tính lại và so sánh trước khi phát ACK.                                                                                     |

Ví dụ `hahaha` có payload `68 61 68 61 68 61` ở hệ hexa. Khung gồm 1 byte header, 6 byte payload và 1 byte CRC8, tổng cộng 8 byte hay 64 nhịp CLK. RX xác định điểm kết thúc từ độ dài trong header và vị trí CRC8. ACK được phát sau khi khung được kiểm tra.

### 3.3. Đồng bộ, lấy mẫu và trình tự truyền nhận

1. TX kéo DATA xuống thấp để yêu cầu START. Ngắt cạnh xuống trên GPIO19 đánh thức task RX.
2. RX kéo CLK xuống khoảng 12 µs để báo READY. Nếu TX thấy trọn xung READY ở lần đầu, TX đưa DATA lên cao. Nếu thiếu READY hoặc đang gửi lại, TX giữ START thấp ít nhất 160 µs.
3. RX đợi DATA trở về mức cao, rồi chờ thêm 24 µs trước nhịp dữ liệu đầu tiên. Với mỗi bit, RX kéo CLK xuống. TX thấy CLK thấp thì đặt bit lên DATA. RX đọc DATA ở cuối pha thấp, ngay trước khi đưa CLK lên cao. TX giữ bit tới khi quan sát CLK lên cao.
4. RX đọc header để xác định số byte còn lại. Với khung dài, RX nghỉ 64 µs giữa các nhóm 128 byte để hai nhân có cơ hội xử lý ngắt. Khi nhận đủ khung, RX kiểm tra độ dài và CRC8.
5. RX phát ACK trên CLK sau khoảng chờ 40 µs nếu khung hợp lệ. TX kiểm tra ACK rồi mới đổi `SEQ` và hoàn thành lượt ghi.

```mermaid
sequenceDiagram
    participant TX as TX · Core 0
    participant RX as RX · Core 1
    TX->>RX: START · DATA xuống thấp
    RX-->>TX: READY · CLK thấp 12 µs
    Note over TX,RX: TX đưa DATA lên cao · RX chờ 24 µs
    loop Mỗi bit trong khung
        RX-->>TX: CLK xuống thấp
        TX->>RX: Đặt bit lên DATA
        Note right of RX: Đọc DATA cuối pha thấp
        RX-->>TX: CLK lên cao
    end
    alt Độ dài và CRC8 hợp lệ
        RX-->>TX: ACK trên CLK theo SEQ
    else Khung bị loại
        Note over TX,RX: TX hết thời gian chờ ACK rồi gửi lại
    end
```

## 4. Xử lý lỗi, timeout và phục hồi

| Sự kiện                                              | Mốc thời gian                                                                                                                                   | Xử lý                                                                             |
| ------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------- |
| TX chờ READY lần đầu                               | Tối đa 80 µs chờ CLK thấp và tối đa 40 µs tiếp theo chờ CLK cao                                                                        | Dùng START dài nếu không thấy trọn xung.                                      |
| RX chờ DATA lên cao sau READY                        | Tối đa 320 µs                                                                                                                                  | Hết hạn thì RX quay về chờ START.                                              |
| TX chờ từng pha CLK                                  | 64 µs mỗi pha. Pha thấp đầu khung hoặc đầu nhóm 128 byte có giới hạn 1.000 µs.                                                       | Hết hạn thì dừng lần truyền hiện tại và thử lại.                         |
| RX phát hiện độ dài không hợp lệ hoặc CRC sai | Khi đọc header mở rộng hoặc kiểm tra cuối khung                                                                                            | Bỏ khung và không phát ACK.                                                     |
| TX chờ ACK                                            | Tối đa 6 ms để thấy CLK thấp. Xung ACK danh định 24 µs cho `SEQ=0` và 48 µs cho `SEQ=1`, với dung sai độ rộng khoảng ±8 µs. | Thiếu ACK hoặc độ rộng ngoài ngưỡng thì gửi lại cùng khung và `SEQ`. |

Giao thức dùng cơ chế **gửi một khung và chờ xác nhận**. TX chỉ đổi số thứ tự 1 bit sau ACK hợp lệ. Nếu RX đã nhận khung nhưng ACK bị mất, RX vẫn xác nhận bản gửi lại có cùng `SEQ` và chỉ giao payload một lần. CRC8 phát hiện lỗi dữ liệu để TX có thể truyền lại. Việc đối chiếu byte TX/RX trong thử nghiệm vẫn cần thiết để kiểm tra chính xác nội dung.

Sau mỗi lần lỗi trong ba lần thử đầu, TX chờ một tick FreeRTOS. Từ lần lỗi thứ tư trở đi, khoảng chờ đặt là 50 ms và firmware in `BENCHMARK WAIT` ở lần lỗi thứ tư. Bản hiện tại tiếp tục thử cho đến khi có ACK, nên ứng dụng có thể chờ lâu nếu dây còn bị ngắt. Khi nối lại, giao thức được thiết kế để đồng bộ lại ở một lần START tiếp theo. **Thử nghiệm ngắt và nối lại dây trên bo chưa có.**

## 5. Khả năng thích nghi và giới hạn hiệu năng

### 5.1. Cơ chế thích nghi đã triển khai

TX dùng tín hiệu READY để quyết định thời điểm kết thúc START. Khi đường truyền trả READY kịp, TX kết thúc START sớm. Khi READY bị bỏ lỡ hoặc khung phải gửi lại, START dài tạo thêm thời gian để RX phát hiện yêu cầu. TX cũng tự giãn khoảng cách giữa các lần thử khi lỗi kéo dài.

Mức thích nghi hiện tại áp dụng cho bắt tay và gửi lại. CLK vẫn có giá trị cấu hình danh định **1,2 MHz**. **Chưa có cơ chế tự đánh giá chất lượng kênh để chọn tần số CLK**, nên yêu cầu tự lựa chọn cấu hình truyền theo điều kiện dây mới được đáp ứng một phần. **Chưa có dữ liệu đánh giá hiệu quả bắt tay theo chiều dài dây.**

### 5.2. Các yếu tố ảnh hưởng đến goodput

| Yếu tố                                 | Ảnh hưởng                                                                                                                                                                                                                                                                                                                       |
| ---------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Chi phí cố định mỗi khung           | START, READY, khoảng chờ trước bit đầu, header, CRC và ACK đều chiếm thời gian. Với `hahaha`, 6 trong 8 byte trên dây là payload. Payload ngắn chịu tỷ lệ chi phí cố định cao hơn.                                                                                                                       |
| Tạo CLK bằng phần mềm                | Tần số khai báo dùng để tính thời gian chờ nửa chu kỳ. Thời gian đọc ghi GPIO, thăm dò cạnh và xử lý bit cũng góp vào độ rộng xung thực tế. Chưa có phép đo tần số CLK bằng thiết bị đo ngoài.                                                                                              |
| Chi phí gọi hàm khi tạo xung         | Bản trước gọi `delay_cycles()` hai lần mỗi bit ở `-Og`. Bản hiện tại đếm chu kỳ ngay trong vòng RX, giảm 128 lượt gọi cho khung 64 bit.                                                                                                                                                                      |
| Xử lý ngắt và khung dài             | Khoảng nghỉ 64 µs mỗi nhóm 128 byte giúp giới hạn thời gian liên tục che ngắt. Khoảng nghỉ làm tăng thời gian truyền khung dài.                                                                                                                                                                                 |
| Điều kiện dây và chi phí gửi lại | Dây dài hơn có thể làm thay đổi thời điểm tín hiệu vượt ngưỡng logic hoặc làm giảm khoảng an toàn khi lấy mẫu. Nếu phát sinh lỗi, timeout và gửi lại làm tăng thời gian nhưng số byte hữu ích của khung vẫn giữ nguyên. Ảnh hưởng thực tế theo chiều dài dây chưa có số liệu. |

## 6. Phương pháp thực nghiệm

### 6.1. Đo goodput của một khung

TX lấy `t_start` bằng `esp_timer_get_time()` ngay trước lần phát START đầu tiên, sau khi đã chuẩn bị header và CRC. TX lấy `t_end` sau khi nhận ACK hợp lệ. Khoảng đo gồm bắt tay, truyền header, payload và CRC, kiểm tra CRC ở RX, ACK và thời gian chờ hoặc gửi lại nếu phát sinh. Việc chuẩn bị khung ở TX và xuất log thực hiện ngoài khoảng đo. [Mã nguồn](main/main.c) · [Tài liệu ESP Timer của Espressif](https://docs.espressif.com/projects/esp-idf/en/v6.0.1/esp32/api-reference/system/esp_timer.html)

```text
elapsed_us = t_end - t_start
goodput_B/s = payload_bytes × 1.000.000 / elapsed_us
goodput_kbit/s = goodput_B/s × 8 / 1.000
```

Chỉ tính số byte payload của khung được xác nhận. Nếu một khung được gửi lại nhiều lần, thời gian các lần thử đều được cộng, payload chỉ được tính một lần. Firmware ghi phần nguyên theo B/s. `clk_hz` là cấu hình xung, còn `goodput` là tốc độ hữu ích đo được trên một lượt gửi đến ACK. Mốc `I (270)` là thời điểm ghi log tính bằng mili giây kể từ khi khởi động, còn `elapsed_us` là thời gian dùng trong công thức.

### 6.2. Kiểm tra đúng dữ liệu và thử theo chiều dài dây

1. Nối dây theo mục 3.1. Build, nạp firmware và mở monitor. Bản demo gửi một khung sau mỗi lần khởi động. [Hướng dẫn bàn giao](BAN_GIAO.md)
2. Ghi độ dài từng dây DATA và CLK, bản firmware và payload. Giữ cùng firmware, payload và cấu hình CLK khi so sánh các chiều dài dây.
3. Ở mỗi cấu hình, đo lặp nhiều lần. Lưu `elapsed_us`, `retries`, `goodput` và đối chiếu toàn bộ các byte hexa trong log TX/RX. Ghi cả lượt lỗi hoặc lượt chưa nhận ACK trong thời gian quan sát.
4. Để kiểm tra phục hồi, ngắt lần lượt dây DATA và CLK trước hoặc trong một lượt truyền, rồi nối lại khi TX còn thử. Ghi kết quả ACK, số bản payload RX giao và thời gian từ lúc nối lại tới khi nhận thành công.

## 7. Kết quả thực nghiệm

### 7.1. Kiểm tra dữ liệu

Trong hai lần đo của bản trước khi bỏ pragma `O2`, log TX và RX đều ghi cùng 6 byte `68 61 68 61 68 61` (`hahaha`). Cả hai lần đều `PASS`, `retries=0`. Đây là đối chiếu nội dung cho payload đã thử. **Kết quả đối chiếu byte cho các mẫu nhị phân có `0x00`, khung dài và chuỗi nhiều khung liên tiếp chưa có.**

### 7.2. Goodput đo được trên bo

Các phép đo dưới đây đều gửi payload `hahaha` dài 6 byte với CLK danh định 1,2 MHz. **Chiều dài dây của các lần đo này chưa được ghi lại.**

| Phiên bản                                           | Số mẫu log | Kết quả | `elapsed_us` (µs) | `retries` |  Goodput (B/s) |
| ----------------------------------------------------- | -----------: | --------- | -------------------: | ----------: | -------------: |
| Trước khi bỏ `#pragma GCC optimize("O2")`        |            2 | PASS      |             285–286 |           0 | 20.979–21.052 |
| Bản `-Og`, còn gọi `delay_cycles()`            |            1 | PASS      |                  334 |           0 |         17.964 |
| Bản `-Og` hiện tại, đếm chu kỳ trong vòng RX |            1 | PASS      |                  281 |           0 |         21.352 |

Log của bản hiện tại.

```text
I (270) gpio_clk: BENCHMARK PASS payload_bytes=6 elapsed_us=281, retries=0, goodput=21352 B/s, clk_hz=1200000
```

Từ hai log `-Og`, thời gian giảm **53 µs** (khoảng **15,9%**) và goodput tăng khoảng **18,9%** sau khi bỏ các lời gọi hàm chờ trong vòng RX. Goodput ở lần đo mới là **21,352 kB/s**, tương đương **170,816 kbit/s**. Mỗi bản `-Og` mới có một mẫu log, nên chưa có số liệu về độ dao động qua nhiều phép đo.

### 7.3. Goodput theo chiều dài dây dẫn

**Chưa có.** Bảng để trống cho số liệu đo theo từng cấu hình dây.

| Dây DATA (cm) | Dây CLK (cm) | Payload (byte) | Số lượt đo | Số lượt TX/RX khớp | Số lần gửi lại | Goodput (B/s) |
| -------------: | ------------: | -------------: | -------------: | ---------------------: | -----------------: | ------------: |
|                |               |                |                |                        |                    |               |

### 7.4. Phục hồi khi mất kết nối

**Chưa có.** Bảng để trống cho kết quả thử trên bo.

| Tình huống                   | Kết quả sau khi nối lại | Thời gian phục hồi | Số payload RX giao |
| ------------------------------ | --------------------------- | --------------------: | ------------------: |
| Ngắt dây DATA rồi nối lại |                             |                       |                     |
| Ngắt dây CLK rồi nối lại  |                             |                       |                     |

## 8. Kết luận

Giao thức thực hiện truyền payload một chiều qua DATA với CLK, READY và ACK phản hồi trên dây thứ hai. Bản hiện tại nhận ACK thành công cho khung 6 byte trong **281 µs**, tương ứng **21.352 B/s** ở lần đo đã ghi. Cần có phép đo lặp theo từng chiều dài dây, đối chiếu nhiều mẫu nhị phân và thử ngắt nối trước khi kết luận về độ ổn định hoặc khả năng phục hồi trên bo. Cơ chế tự chọn tốc độ theo chất lượng kênh chưa được triển khai.
