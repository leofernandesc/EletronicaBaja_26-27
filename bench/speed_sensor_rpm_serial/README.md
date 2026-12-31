# Teste serial do RPM integrado

Projeto ESP-IDF de bancada que compila diretamente o componente
`../../components/speed_sensor` do firmware principal. A leitura de RPM usa
`speed_sensor_read()` e `reading.rpm`, a mesma API que alimenta o CSV do Baja.
A aplicação apenas apresenta contagem, incremento, período, frequência, RPM,
idade do último pulso e estado. Não inicializa GPS nem SD.

## Configuração e execução

GPIO27, subida, 8 eventos por volta, timeout de 500 ms, filtro de 0 µs,
atualização a cada 200 ms e UART a 115200 baud. As configurações do sensor
podem ser ajustadas em menuconfig. O sinal deve ser condicionado a 3,3 V,
com GND comum; confirme a tensão no osciloscópio antes de conectar.

A partir da raiz do repositório:

```sh
source ~/.espressif/v6.0.2/esp-idf/export.sh
cd bench/speed_sensor_rpm_serial
idf.py set-target esp32
idf.py menuconfig
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

Confirme a porta USB no computador. Para fechar o monitor, use Ctrl+].
O cabeçalho `[RPM_TEST]` identifica a aplicação, a versão e os parâmetros.
O período fica indisponível até a segunda borda válida e após o timeout.
O RPM zera depois de 500 ms sem pulsos, na próxima atualização; após a
retomada, o período da parada é descartado.

Compare RPM e frequência com uma referência independente de rotação e com
o osciloscópio, usando a roda de oito lacunas. A correspondência de oito
bordas por volta precisa corresponder à geometria realmente medida.
