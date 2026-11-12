# Validação de bancada do sensor Hall

Projeto ESP-IDF independente para ESP32-WROOM-32. Captura bordas do sensor por
interrupção GPIO, mede período e frequência, estima RPM a partir dos 69 dentes
da engrenagem e grava as mesmas informações essenciais da saída serial prevista
em um CSV no cartão microSD. O firmware não inclui GPS, LoRa, pressão nem o
restante da aplicação Baja.

## Origem e análise dos componentes

As branches remotas disponíveis na inspeção foram `main`, `feature/gps` e
`feat/speed-sensor`. `feat/speed-sensor` é a mais recente e completa para este
trabalho (commit `434ddd1ff0eba950d8a9e82c242244f1edec58cf`). O checkout-base
estava em `feature/gps` e tinha uma alteração local em `sdkconfig`; ela foi
preservada. A branch desta entrega parte de `feat/speed-sensor` numa worktree
separada.

Os arquivos `components/speed_sensor/speed_sensor.c`, `speed_sensor.h`,
`speed_measurement.c`, `speed_measurement.h` e `CMakeLists.txt` foram extraídos
do componente original. `Kconfig.projbuild` foi reduzido aos parâmetros da
bancada, sem calibração de distância linear. `speed_sensor.c` continua usando
interrupção GPIO e timestamp por `esp_timer`; a ISR somente atualiza contagem,
instante e período sob seção crítica. A extensão `period_available` distingue
um intervalo atual de um `period_us` histórico retido depois do timeout.

O componente `datalogger` (`datalogger.c`, `datalogger.h`, `CMakeLists.txt` e
`Kconfig.projbuild`) foi copiado sem alterar sua implementação. Ele monta o
cartão em FAT por SPI, preserva os dados existentes, não formata cartão quando
a montagem falha, e sincroniza cada linha gravada com `fflush`, `fsync` e
`fclose`. O logger do firmware principal também usa fila entre aquisição e
gravação e tenta montar novamente após falhas; a aplicação desta bancada adota
essa separação e a política de nova tentativa a cada 2 s, com uma fila de 32
amostras.

Dependências ESP-IDF: `esp_driver_gpio`, `esp_driver_spi`, `esp_driver_sdspi`,
`esp_timer`, `fatfs`, `sdmmc`, `heap` e `freertos`. Não há
dependências de GPS, LoRa ou sensores adicionais.

## Configuração padrão

| Parâmetro | Padrão |
|---|---:|
| Alvo | `esp32` |
| GPIO de entrada | 27 |
| Borda | Subida (`RISING`) |
| Timeout sem pulsos | 1000 ms |
| Intervalo mínimo entre pulsos | 0 µs (filtro desligado) |
| Pulsos por revolução | 69 (hipótese a validar) |
| Intervalo de amostragem/gravação | 200 ms |
| Pull-up/pull-down interno do GPIO | Desabilitados |
| Cartão SD | SDSPI; CLK=18, CS=5, MISO=19, MOSI=23 |
| Ponto de montagem | `/sdcard` |

Os parâmetros do sensor e do SD podem ser revisados em `idf.py menuconfig`.
Selecione um GPIO que não conflite com os quatro pinos SPI. O driver também
rejeita pinos 6–11 do ESP32 clássico, normalmente ligados à flash.

`CONFIG_ESP_TIMER_IN_IRAM=y` é fornecido por `sdkconfig.defaults`. A tarefa
principal fica fixada no CPU0 para atender à afinidade exigida pelo serviço de
interrupção GPIO do driver. A aquisição lê snapshots curtos do driver; a escrita
no SD ocorre em outra tarefa e não bloqueia a captura por interrupção.

## O que é gravado

Cada inicialização cria um par de arquivos com um identificador aleatório de
oito caracteres hexadecimais, conferido no cartão para evitar reutilizar um nome
existente. No ponto de montagem padrão, os nomes têm o formato
`/sdcard/XXXXXXXX.CSV` e `/sdcard/XXXXXXXX.LOG`. Isso mantém cada ensaio separado
mesmo quando configurações ou execuções mudam.

O CSV contém somente os campos essenciais que seriam apresentados na saída
serial:

```text
pulse_count,period_us,frequency_hz,rpm,time_since_last_pulse_ms,state
```

Uma linha é amostrada a cada 200 ms. O tempo desde o último pulso é vazio antes
de qualquer pulso e passa a ser preenchido quando há uma borda aceita. Período,
frequência e RPM ficam vazios sem uma medição válida; depois do timeout, período
fica vazio e frequência/RPM são gravados como zero. A contagem acumulada não é
zerada na parada. O CSV não contém velocidade linear, timestamps absolutos,
identificador de boot ou diagnósticos do logger.

Exemplo apenas ilustrativo, calculado para período de 8.696 µs; não é um
resultado de ensaio físico:

```text
pulse_count,period_us,frequency_hz,rpm,time_since_last_pulse_ms,state
0,,,,,SEM_PULSOS
1,,,,0.000,PRIMEIRO_PULSO
70,8696,114.995400,99.996000,8.000,MEDINDO
70,,,0.000000,1000.000,TIMEOUT
```

O arquivo `.LOG` separado registra eventos de montagem, perdas na fila e erros,
com tempo de atividade e os totais `queue_drops_total`, `lost_rows_total`,
`logger_failures_total` e `tail_repairs_total`. Uma falha de formatação também
gera `FORMAT_ERROR`. A separação mantém o CSV de medições com seis colunas e
torna visível a perda de amostras mesmo quando o cartão permanece montado.
Durante uma indisponibilidade do cartão, os totais são escritos no próximo
evento de montagem bem-sucedida.

O firmware não imprime as amostras no monitor serial. Mensagens de erro ou
estado de montagem do ESP-IDF ainda podem aparecer no console; os dados de
medição ficam no cartão.

### Estados

| Estado | Interpretação |
|---|---|
| `SEM_PULSOS` | Nenhuma borda desde a inicialização e ainda dentro do timeout inicial |
| `PRIMEIRO_PULSO` | Uma borda aceita; aguarda a próxima para medir período |
| `MEDINDO` | Período atual válido; frequência e RPM calculadas |
| `TIMEOUT` | Timeout inicial expirou sem bordas, ou o último pulso ficou velho |
| `ERRO` | Falha ao inicializar/ler o sensor ou inconsistência dos dados |

Após uma pausa, o driver descarta o intervalo que atravessou o timeout. A
primeira borda de retomada gera `PRIMEIRO_PULSO`; a segunda permite voltar a
`MEDINDO`. Embora o driver mantenha o último `period_us` bruto para compatibilidade,
o firmware não grava esse valor antigo como período atual.

## Cálculo e referências

Considerando inicialmente um pulso da borda selecionada por dente:

```text
frequency_hz = 1.000.000 / period_us
rpm = frequency_hz * 60 / pulses_per_revolution
```

Com 69 pulsos/revolução, RPM = `60.000.000 / (period_us * 69)`. Essa relação
é uma hipótese de ensaio e deve ser confirmada pela contagem mecânica de uma
volta; não se presume que cada dente gere exatamente um pulso.

| RPM | Frequência | Período aproximado |
|---:|---:|---:|
| 60 | 69 Hz | 14.493 µs |
| 100 | 115 Hz | 8.696 µs |
| 200 | 230 Hz | 4.348 µs |
| 300 | 345 Hz | 2.899 µs |
| 500 | 575 Hz | 1.739 µs |
| 1.000 | 1.150 Hz | 870 µs |

Os testes automatizados usam a conversão em `double` com período inteiro em
microssegundos, com tolerâncias explícitas. Os valores da tabela são
arredondados para referência e não são usados como constantes de cálculo.

## Cartão microSD e logger

O componente reutilizado usa SD por SPI e monta em `/sdcard` por padrão. Os
pinos SPI padrão são os do logger do repositório (`CLK=18`, `CS=5`, `MISO=19`,
`MOSI=23`), todos configuráveis pelo menuconfig. O cartão precisa estar
preparado com FAT compatível. Não há formatação automática: uma falha de montagem
preserva o conteúdo do cartão.

O escritor consome uma fila de 32 registros. Se o SD falhar, a aquisição segue
e o escritor tenta remontar a cada 2 s; amostras que não puderem ser mantidas na
fila ou gravadas durante a indisponibilidade podem ser perdidas. Esses totais
ficam no arquivo de diagnóstico `.LOG` e mensagens de erro também aparecem no
console. Cada registro gravado passa por sincronização ao cartão; isso melhora a
persistência por linha, mas não torna FAT imune a remoção do cartão ou corte de
alimentação durante gravações.

O intervalo configurado é convertido em um número inteiro de ticks do FreeRTOS,
arredondado para cima. Assim, não vira zero em configurações com baixa frequência
de tick; o intervalo real tem a resolução de `CONFIG_FREERTOS_HZ` (por exemplo,
10 ms configurados com 10 Hz resultam em 100 ms).

## Interface elétrica

Há observações experimentais anteriores de uma configuração com sensor
alimentado em 5 V, pino 1 em VCC, pino 2 em sinal, pino 3 em GND e resistor
externo de pull-up de 1 kΩ. Essas observações não validam definitivamente a
pinagem, o tipo de saída, a tensão de saída ou a compatibilidade elétrica do
sensor específico.

Antes de conectar ao ESP32:

1. Confirme a pinagem da unidade física e mantenha GND comum entre o sensor,
   circuito de condicionamento e ESP32.
2. Observe o sinal diretamente entre sinal e GND com o osciloscópio e meça sua
   amplitude. Não aplique 5 V diretamente ao GPIO, cujo nível lógico é cerca de
   3,3 V.
3. Só use pull-up externo para 3,3 V se a saída for comprovadamente compatível,
   como uma saída open-collector apropriada. Se a saída for ativa de 5 V, use
   adaptação de nível/condicionamento adequada antes do GPIO.
4. Os pull-ups e pull-downs internos estão desligados e não substituem o
   condicionamento externo.
5. Verifique ruído, transições, amplitude e pulsos espúrios no osciloscópio.
   O filtro de intervalo mínimo é apenas temporal e não substitui condicionamento
   elétrico.
6. Fixe firmemente sensor, engrenagem e suporte. Use proteção contra contato,
   mantenha mãos/cabos afastados do conjunto rotativo e aumente a rotação
   gradualmente.

O módulo SD também precisa de ligação SPI e referência de terra corretas. Confira
as exigências elétricas do leitor/cartão usados; a configuração do logger não
confirma automaticamente os níveis elétricos do módulo físico.

## Ensaios de validação

Use inicialmente o GPIO de entrada sem ligar o sensor ao ESP32 até validar o
nível elétrico. Salve o CSV e compare o mesmo sinal condicionado no osciloscópio.

### A — Sensor parado

Confirme contagem estável, linhas `SEM_PULSOS` antes do timeout e `TIMEOUT`
depois dele. Verifique que a aquisição e o cartão continuam funcionando sem
travamentos.

### B — Passagem manual de objeto metálico

Passe o objeto lentamente diante do sensor. Verifique se a contagem incrementa
nas transições observadas; não exija RPM estável nesse teste. Repita sem transição
para procurar contagens espúrias.

### C — Uma volta da engrenagem de 69 dentes

Marque uma referência mecânica. Movimente lentamente uma volta completa e
compare a diferença de `pulse_count` com 69 usando a mesma borda configurada.
Repita algumas voltas. Divergências pedem investigação de geometria,
posicionamento, saída do sensor e condicionamento antes de atribuir a causa ao
software.

### D — Rotação contínua

Gire o conjunto gradualmente e compare frequência e período do CSV com o
osciloscópio no sinal. Verifique que a frequência aumenta com a rotação e que a
RPM corresponde à hipótese de 69 pulsos/revolução. Não exceda a rotação segura
do conjunto mecânico.

### E — Parada e retomada

Produza pulsos, pare por mais que o timeout e retome. Confirme `TIMEOUT` e RPM
zero durante a parada, `PRIMEIRO_PULSO` na primeira borda da retomada e uma nova
medição válida somente depois da segunda. Confirme que `pulse_count` não zera.

### F — Ruído e pulsos espúrios

Com sinal condicionado e osciloscópio conectado, experimente valores crescentes
de intervalo mínimo entre pulsos. Veja se transições curtas/espúrias são
rejeitadas sem eliminar pulsos legítimos na maior rotação prevista. Esse filtro
não é um substituto do circuito elétrico de condicionamento.

Testes de software não validam a pinagem física, a amplitude do sinal, a
quantidade de pulsos por volta, a segurança mecânica ou a comparação real com o
osciloscópio.

## Testes host

Os testes não dependem de ESP32, sensor ou cartão. Na raiz deste projeto:

```bash
cc -std=c11 -Wall -Wextra -Werror \
  -Icomponents/speed_sensor \
  components/speed_sensor/speed_measurement.c \
  tests/test_speed_measurement.c -lm \
  -o /tmp/test_speed_sensor_validation
/tmp/test_speed_sensor_validation
```

Eles cobrem conversão período/frequência/RPM, 69 pulsos por volta, rejeição de
período zero, início antes do segundo pulso, timeout e RPM zero, retomada,
intervalo mínimo, contagem acumulada, alteração de pulsos por volta, período
histórico e contagens acima de 32 bits.

## Ubuntu: configurar, compilar e gravar

No diretório do repositório:

```bash
source ~/esp-idf/export.sh
cd bench/speed_sensor_validation
idf.py -B /tmp/speed_sensor_validation_build set-target esp32
idf.py -B /tmp/speed_sensor_validation_build menuconfig
idf.py -B /tmp/speed_sensor_validation_build build
```

Se o ESP-IDF estiver instalado no local usado nesta estação, carregue o ambiente
com `source ~/.espressif/v6.0.2/esp-idf/export.sh` em vez do primeiro comando.
O `-B` mantém os arquivos gerados fora da árvore com caminho acentuado; sem
isso, o ESP-IDF 6.0.2 deste ambiente gerou um caminho inválido para
`picolibc.specs` durante a compilação.
No menuconfig, revise **Speed sensor validation bench** e **Configurações do
módulo de cartão SD SPI**. Garanta que o GPIO do sensor não colida com CLK, CS,
MISO ou MOSI.

Identifique a porta do ESP32 conectando-o por USB e conferindo, por exemplo:

```bash
ls -l /dev/serial/by-id/
ls /dev/ttyUSB* /dev/ttyACM*
```

Confirme a porta no computador e substitua o exemplo abaixo. Gravar o firmware
é uma ação manual; a compilação não faz flash:

```bash
idf.py -B /tmp/speed_sensor_validation_build -p /dev/ttyUSB0 flash
```

O logger não depende do monitor serial para registrar amostras. Remova o cartão
com o equipamento desligado e localize o par de arquivos `.CSV` e `.LOG` criado
na inicialização mais recente. Não remova o cartão durante uma gravação.
