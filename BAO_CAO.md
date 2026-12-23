# Báo cáo thiết kế giao tiếp GPIO giữa hai nhân ESP32

**Kết quả trên ESP32-WROOM-32** — Trong 36 lần gửi liên tiếp, nội dung RX hiển thị khớp với TX ở cả 36 khung. Mỗi khung mang 79 byte. Goodput tính theo tổng thời gian ghi đạt **2,065 Mbit/s**, tương ứng **306,08 µs/khung**. Tất cả các khung nhận thành công đều có CLK mục tiêu 3 MHz.

> **Phạm vi số liệu.** Bản đo có tiền tố SHA-256 của ELF là `fad455fd3`, phát triển từ commit `aa7c2c5` với ba thay đổi trong driver gồm ACK cố định 2 µs, vòng nhận bit `do...while` và bỏ khoảng nghỉ sau mỗi 128 byte. Mã nguồn tại `aa7c2c5` vẫn dùng ACK 2/4 µs. Các số liệu đo dạng sóng ở mục 5.2 thuộc bản thử trước đó.

## 1. Bài toán và phạm vi

Thiết kế giao tiếp giữa hai task chạy trên hai nhân của cùng một ESP32-WROOM-32. Payload phải đi qua tối đa hai dây GPIO bên ngoài. Mục tiêu là tăng tốc độ truyền dữ liệu hữu ích, bảo toàn nội dung, kích thước và thứ tự, đồng thời thích nghi khi điều kiện đường truyền thay đổi.

| Yêu cầu                                            | Cách thực hiện và mức kiểm chứng                                                                                                                                             |
| ---------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Một bo, hai task, hai dây                          | ESP-IDF, TX ghim trên Core 0, RX ghim trên Core 1. Hai dây trực tiếp, không thêm linh kiện.                                                                                 |
| Không dùng ngoại vi truyền thông cho liên kết | Đọc và ghi thanh ghi GPIO bằng CPU. USB UART chỉ dùng nạp chương trình và đọc log.                                                                                     |
| Dữ liệu nhị phân                                 | Truyền theo độ dài, mỗi khung mang 1–2.048 byte. Bản cuối trên bo đã thử chuỗi 79 byte.                                                                                |
| Xử lý lỗi                                         | CRC-8, kiểm tra độ dài, timeout, ACK cố định 2 µs, gửi lại và loại bản trùng. Chưa đo phục hồi sau khi rút dây trên bản cuối.                                |
| Tự thích nghi với kênh                           | RX điều chỉnh CLK mục tiêu từ 2 đến 3 MHz theo kết quả nhận. Đã thử thuật toán trên máy tính. Chưa đo quá trình giảm và tăng tốc trên bo khi thay dây. |

## 2. Kiến trúc

| Dây    | Ngõ ra        | Ngõ vào      | Vai trò                                |
| ------- | -------------- | -------------- | --------------------------------------- |
| DATA    | GPIO4, Core 0  | GPIO19, Core 1 | START và khung dữ liệu               |
| CLK/ACK | GPIO18, Core 1 | GPIO5, Core 0  | READY, xung yêu cầu từng bit và ACK |

Dữ liệu ứng dụng đi một chiều từ TX đến RX. RX điều khiển nhịp truyền và trả xác nhận qua cùng dây CLK. Hai chân ra hoạt động ở chế độ output, hai chân vào bật kéo lên nội. Khi rảnh, cả hai dây ở mức cao.

Trong [main.c](main/main.c), `app_main()` tạo hai task bằng `xTaskCreatePinnedToCore()`. Mỗi task có độ ưu tiên 5 và stack 4.096 byte. RX cài driver rồi gọi `xTaskNotifyGive()` để đánh thức TX đang chờ bằng `ulTaskNotifyTake()`. Thông báo giữa hai task chỉ dùng khi khởi tạo. Sau đó TX gửi bản tin lặp lại, nghỉ 500 ms sau mỗi lần ghi. RX chờ khung và in nội dung nhận được.

[Lớp giao thức](components/gpio_link/gpio_link.c) đóng khung, kiểm tra CRC và SEQ, xử lý gửi lại. [Lớp GPIO](components/gpio_link/gpio_phy.c) điều khiển tín hiệu, lấy mẫu và xử lý timeout. Hai chân ra dùng push-pull. RX chủ động phát CLK, không dùng clock stretching.

## 3. Khung truyền và đồng bộ

### 3.1. Biểu diễn dữ liệu

Mỗi byte truyền từ bit thấp đến bit cao (LSB trước). Bit 7 của byte đầu là SEQ. Bảy bit còn lại chứa độ dài hoặc giá trị 0 để báo độ dài mở rộng.

| Payload         | Cấu trúc theo thứ tự truyền                  | Phụ phí |
| --------------- | ------------------------------------------------- | --------: |
| 1–127 byte     | `[SEQ + LEN7] [DATA] [CRC8]`                    |    2 byte |
| 128–2.048 byte | `[SEQ + 0] [LEN thấp] [LEN cao] [DATA] [CRC8]` |    4 byte |

CRC tính bằng `esp_rom_crc8_le(0, frame, end)` trên toàn bộ header và payload. Byte `0x00` bên trong payload vẫn là dữ liệu hữu ích. Độ dài xác định điểm kết thúc khung nên không cần byte STOP. START, READY và ACK là các chuyển mức riêng.

Với 79 byte, header đầu tiên là `0x4F` khi SEQ bằng 0, tiếp theo là `0xCF` khi SEQ bằng 1. Mỗi khung dài 81 byte, cần 648 cạnh dữ liệu. Tỷ lệ payload trong khung là 79/81 ≈ 97,53%, chưa tính thời gian đồng bộ, ACK và gửi lại.

### 3.2. Lưu đồ truyền và nhận

```mermaid
flowchart TD
    A["TX đóng khung và tính CRC-8"] --> B["TX kéo DATA thấp để yêu cầu gửi"]
    B --> C{"Bắt tay READY thành công?"}
    C -->|Không| R["TX chờ rồi gửi lại cùng SEQ"]
    R --> B
    C -->|Có| D["RX đảo CLK, TX đặt DATA, RX chờ rồi lấy mẫu"]
    D --> E{"Độ dài hợp lệ và CRC đúng?"}
    E -->|Không| F["RX bỏ khung, không ACK và giảm CLK nếu có thể"]
    F --> R
    E -->|Có| G["RX phát ACK cố định 2 µs"]
    G --> H{"SEQ mới?"}
    H -->|Có| I["RX giao payload một lần và xét tăng CLK"]
    H -->|Không| J["RX bỏ bản trùng"]
    G --> K{"TX nhận ACK hợp lệ?"}
    K -->|Không| R
    K -->|Có| L["TX đảo SEQ và hoàn tất lần ghi"]
```

1. RX thăm dò DATA trong khoảng 1 ms. Nếu chưa có START, RX chờ ngắt cạnh xuống. Khi TX kéo DATA thấp, RX kéo CLK thấp để trả READY. TX đưa DATA lên cao, RX đưa CLK lên cao và chờ 1 µs trước cạnh đầu.
2. RX tạo cạnh xuống cho bit đầu rồi luân phiên cạnh lên và xuống. TX chờ đúng mức CLK và đặt bit tương ứng trên DATA. RX chờ rồi đọc thanh ghi đầu vào. Cả hai cạnh đều mang dữ liệu (DDR).
3. RX ghép tám bit trong vòng `do...while`. TX và RX tạm che ngắt trên từng nhân khi truyền dữ liệu. Bản đo không mở lại ngắt giữa các nhóm 128 byte. Khung dài vì thế có thể làm tăng độ trễ phục vụ ngắt. Khi kết thúc hoặc thoát do lỗi, driver khôi phục trạng thái ngắt.
4. RX phát một xung ACK mức thấp danh định **2 µs** cho cả hai giá trị SEQ. TX chấp nhận độ rộng đo được từ 1,5 đến 2,5 µs. ACK không mang số thứ tự. TX chỉ có một khung đang chờ xác nhận và chỉ đảo SEQ sau khi nhận ACK hợp lệ.
5. Nếu ACK bị mất, TX gửi lại cùng SEQ. RX vẫn ACK khung hợp lệ trùng SEQ nhưng không giao payload lần thứ hai và không tính khung trùng vào chuỗi tăng tốc.

### 3.3. Xử lý lỗi, timeout và phục hồi

| Tình huống            | Xử lý                                                                                                                                             |
| ----------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- |
| Không thấy READY      | TX chờ CLK xuống tối đa 320 µs, sau đó chờ CLK trở lại cao tối đa 40 µs. RX chờ DATA trở lại cao tối đa 320 µs.                  |
| Thiếu cạnh CLK        | TX dùng hạn chờ tính từ đầu byte, 256 µs cho byte đầu khung và 64 µs cho các byte khác.                                               |
| Sai độ dài hoặc CRC | RX không giao dữ liệu, không phát ACK và chờ DATA trở về mức cao.                                                                         |
| Chờ ACK                | TX chờ nhanh 8 µs rồi chuyển sang chờ dài. Tổng hạn chờ bắt đầu ACK là 64 µs với khung tối đa 128 byte, 6 ms với khung lớn hơn. |
| Thử gửi thất bại    | TX giữ nguyên khung và SEQ. Lần đầu chờ 32 µs, lần 2–3 chờ một tick, từ lần 4 chờ 50 ms mỗi lần.                                   |

Một lần thử có timeout nhưng `gpio_link_write()` không có hạn chờ tổng. Khi dây đứt, hàm có thể chờ vô hạn. Sau khi nối lại, lần thử tiếp theo có thể thành công nếu timing phù hợp. CRC-8 không bảo đảm phát hiện mọi mẫu lỗi. SEQ một bit phù hợp với cơ chế chỉ có một khung đang chờ ACK.

### 3.4. Cơ chế tự thích nghi

RX điều chỉnh thời điểm lấy mẫu giữa các khung. TX bám theo cạnh CLK nên hai bên không cần trao đổi cấu hình tốc độ hay biết trước chiều dài dây.

| Sự kiện                                                                     | Hành động của RX                                                                                                                |
| ----------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------- |
| Khởi tạo                                                                    | Đặt mục tiêu 3 MHz, cũng là giới hạn trên của ứng dụng.                                                                 |
| RX từ chối khung do bắt tay không hoàn tất, độ dài sai hoặc CRC sai | Xóa bộ đếm khung đúng và giảm 50 kHz, thấp nhất 2 MHz.                                                                    |
| Nhận đủ 5 khung mới hợp lệ liên tiếp khi dưới mức trần            | Tăng 50 kHz, tối đa 3 MHz, rồi đếm lại từ đầu.                                                                            |
| TX mất ACK nhưng RX đã nhận đúng                                       | Timeout phía TX dẫn đến gửi lại. RX bỏ bản trùng sau khi ACK. Riêng việc mất ACK không trực tiếp làm RX giảm tốc. |

Với CPU 240 MHz, số chu kỳ chờ lấy mẫu là `round(240.000.000 / (2 × CLK_mục_tiêu))` khi tần số tính bằng Hz. RX tạo một cạnh CLK, chờ đến ngưỡng rồi đọc DATA. Giảm CLK cho TX thêm thời gian phản hồi.

| CLK mục tiêu | Chu kỳ CPU chờ | Thời gian tương ứng |
| -------------: | ---------------: | ----------------------: |
|       3,00 MHz |               40 |                166,7 ns |
|       2,95 MHz |               41 |                170,8 ns |
|       2,90 MHz |               41 |                170,8 ns |
|       2,50 MHz |               48 |                200,0 ns |
|       2,00 MHz |               60 |                250,0 ns |

Do làm tròn, 21 mức danh định chỉ tạo 19 ngưỡng chờ khác nhau. Trường `clk_target_hz` ghi mức cấu hình của khung RX vừa nhận thành công. Cần đo dạng sóng để xác định tần số vật lý. Thuật toán dựa trên lỗi nhận nên không phân biệt được lỗi do dây, nhiễu và độ trễ xử lý của CPU.

## 4. Phương pháp đo

TX gọi `esp_timer_get_time()` ngay trước và sau `gpio_link_write()`. Thời gian ghi gồm đóng khung, tính CRC, truyền, chờ ACK và các lần thử lại nếu có. TX in dữ liệu trước khi bắt đầu đo, in goodput và nghỉ 500 ms sau khi đo. RX in độc lập trên Core 1. UART chỉ hiển thị kết quả. Không dùng khoảng cách giữa hai dòng log làm thời gian truyền.

```text
Goodput từng khung (bit/s) = floor(8 × số byte payload × 1.000.000 / thời gian ghi tính bằng µs)
Goodput tổng hợp (bit/s)   = 8 × tổng số byte payload đã xác nhận × 1.000.000 / tổng thời gian ghi tính bằng µs
```

Mỗi payload chỉ tính một lần. Header, CRC, ACK, dữ liệu đệm và các bản truyền lại không cộng vào tử số. Demo lấy `sizeof(data) - 1` để loại ký tự kết thúc chuỗi C. Goodput tổng hợp phản ánh thời gian thực hiện các lần ghi, không bao gồm khoảng nghỉ của ứng dụng.

## 5. Kết quả thực nghiệm

### 5.1. Bản ACK cố định 2 µs

Thiết bị dùng ESP-IDF 6.0.1, CPU 240 MHz. Sau khi reset, kiểm tra tiền tố ELF trên COM22 rồi thu 36 bộ log TX, RX và goodput. Dưới đây là một bộ log thực tế.

```text
I (18111) TX: Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen
I (18111) RX: Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen | clk_target_hz=3000000
I (18111) goodput: 2065359 bit/s
```

| Số khung | Goodput ghi trên COM22 | Thời gian ghi suy ra từ 632 bit |
| --------: | ----------------------: | --------------------------------: |
|        35 |         2.065.359 bit/s |                           306 µs |
|         1 |         2.045.307 bit/s |                           309 µs |

Tổng payload là 2.844 byte trong 11.019 µs. Goodput tổng hợp bằng `36 × 79 × 8 × 1.000.000 / 11.019 ≈ 2.064.797 bit/s`. Cả 36 chuỗi RX đều khớp chuỗi TX. Vì demo lặp cùng một chuỗi và không ghi bộ đếm retry, kết quả chưa xác định số lần gửi lại hay chứng minh thứ tự giao từng khung riêng biệt.

| Phiên bản                                                  | Số khung | Goodput tổng hợp |
| ------------------------------------------------------------ | --------: | -----------------: |
| RX dùng `for`, bỏ khoảng nghỉ giữa khung, ACK 2/4 µs |        54 |       1,885 Mbit/s |
| RX dùng `do...while`, ACK 2/4 µs                         |        36 |       2,058 Mbit/s |
| RX dùng `do...while`, ACK cố định 2 µs                |        36 |       2,065 Mbit/s |

Mã máy của vòng nhận `do...while` bớt một lệnh nhảy trên mỗi bit so với bản `for` đã kiểm tra. Việc đổi ACK từ 2/4 µs sang 2 µs đi kèm mức giảm thời gian ghi trung bình từ 307,08 xuống 306,08 µs, tương ứng tăng khoảng 0,33% goodput. Khung 81 byte chưa chạm mốc 128 byte, nên phép đo này không đánh giá được lợi ích bỏ khoảng nghỉ trên khung dài.

### 5.2. Dữ liệu tham khảo từ bản thử 1.000 khung

Bản thử cũ dùng ACK 2/4 µs, đánh số khung bằng hai byte đầu của payload 79 byte và có bộ đếm lỗi. Goodput toàn đợt dùng tổng thời gian gửi liên tục 1.000 khung, bao gồm khoảng cách giữa các lần ghi. Đây là phép đo khác mục 5.1.

| CLK cấu hình | Goodput toàn đợt | Quan sát                                             |
| -------------: | ------------------: | ----------------------------------------------------- |
|        2,0 MHz |        1,874 Mbit/s | Lượt đo đối chiếu dạng sóng, không gửi lại |
|        2,2 MHz |        1,874 Mbit/s | Ba lượt đều đúng, không gửi lại              |
|        3,0 MHz |        2,093 Mbit/s | Ba lượt đều đúng, không gửi lại              |
|        3,5 MHz |                  — | 100 lỗi CRC, chưa hoàn thành khung đầu          |
|        4,0 MHz |                  — | 100 lỗi CRC, chưa hoàn thành khung đầu          |

Trong lượt bắt sóng 3 MHz của bản thử (ELF `2363e43f8`), PulseView thu 50 triệu mẫu ở 24 MS/s. D0 là DATA và D1 là CLK trên bản ghi. Giải mã độc lập cho kết quả đúng 1.000 header, 1.000 payload và 1.000 CRC. Cả 30 ACK bắt đầu muộn hơn 8 µs đều được TX nhận hợp lệ.

| Đại lượng trên dạng sóng bản thử                                                           |          Giá trị |
| --------------------------------------------------------------------------------------------------- | -----------------: |
| Thời gian trung bình từ cạnh dữ liệu đầu đến cạnh cuối                                  |         282,87 µs |
| CLK trung bình khi truyền khung, tính bằng 647 khoảng cạnh chia cho hai lần thời gian trên |          1,144 MHz |
| Khoảng cạnh trung bình trong byte / qua ranh giới byte                                          | 403,45 / 676,39 ns |
| Độ trễ từ cạnh CLK đến khi DATA đổi mức, trung bình / lớn nhất quan sát               |  152,8 / 208,33 ns |
| Độ rộng ACK trung bình cho SEQ 0 / SEQ 1                                                        |  2,012 / 4,001 µs |

### 5.3. Yếu tố giới hạn tốc độ

Ở 240 MHz, cấu hình CLK 3 MHz đặt ngưỡng chờ lấy mẫu bằng 40 chu kỳ CPU, khoảng 166,7 ns. Một khoảng cạnh còn gồm đọc ghi GPIO, kiểm tra vòng lặp và ghép bit. Vì vậy tần số CLK trên dây thấp hơn giá trị cấu hình. Tại ranh giới byte, RX cần chốt dữ liệu và TX phải chuẩn bị byte tiếp theo.

Tăng CLK làm giảm thời gian chờ. Các lỗi CRC ở 3,5 và 4 MHz phù hợp với khả năng RX lấy mẫu quá sớm. Máy phân tích logic có độ phân giải khoảng 41,7 ns và không quan sát được lệnh đọc GPIO bên trong CPU, nên chưa xác định được nguyên nhân duy nhất. Kết quả 3 MHz chỉ áp dụng cho điều kiện thử đã ghi nhận.

### 5.4. Chiều dài dây và phục hồi

**Chưa có số liệu đối chứng trên cùng bản bàn giao.** Đã có quan sát nhận đúng khi thay dây khoảng 40 cm và 90 cm trong quá trình phát triển. Chưa gắn được từng lượt đo của bản cuối với chiều dài xác nhận của cả hai dây.

| Chiều dài danh nghĩa | Số lượt | Số lượt đúng | Goodput trung bình (bit/s) |
| ----------------------- | ---------: | ----------------: | --------------------------: |
| 40 cm                   |            |                   |                             |
| 90 cm                   |            |                   |                             |

**Chưa đo thời gian phục hồi trên bo.** Để kiểm tra, gửi các khung có số thứ tự trong payload, ngắt lần lượt từng dây rồi nối lại khi TX đang thử gửi. Không reset bo. Đo thời gian từ khi nối lại đến ACK hợp lệ đầu tiên, kiểm tra RX có giao trùng payload và ghi lại các mức CLK. Khi so sánh chiều dài dây, giữ nguyên firmware, số khung, kích thước payload và cách mắc đầu đo.

| Tình huống              | Dữ liệu sau khi nối lại | Thời gian đến ACK hợp lệ | Số lần giao payload |
| ------------------------- | --------------------------- | ----------------------------: | --------------------: |
| Ngắt rồi nối lại DATA |                             |                               |                       |
| Ngắt rồi nối lại CLK  |                             |                               |                       |

## 6. Kết luận

Bản DDR dùng ACK cố định 2 µs đạt **2,065 Mbit/s** với payload 79 byte. Trong 36 khung quan sát, RX luôn ghi nhận mức mục tiêu 3 MHz. Kết quả này xác nhận việc truyền chuỗi thử ở mức trần. Khả năng tự giảm tốc, tăng tốc trở lại và phục hồi sau khi mất kết nối vẫn cần kiểm chứng trên bo. Cũng cần đo độ trễ ngắt với payload dài trước khi đánh giá hiệu năng ở kích thước tối đa 2.048 byte.
