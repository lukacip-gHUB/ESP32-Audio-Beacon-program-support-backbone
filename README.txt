# Architecture
- ESP32 remote/sender. UART controlled and powered. Sends desired sound characteristics
to receiver ESP32 controlling amplifiers and DAC.
- ESP-NOW bridge between. Wi-Fi adjacent communcation protocol by Espressif.
- ESP32 receiver. Two variants. 
One for working with a max98357A I2S 2-in-1 DAC/amplifier. Main issue is sampling threshold of 96kHz.
Other for working with a pcm5102A I2S DAC. You will need a separate amplifier to connect to the pcmA,
or you can use any modern active speaker (headphones, desktop speaker, etc), due to them having their own.
