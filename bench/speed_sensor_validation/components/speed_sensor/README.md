# Driver de velocidade

Extraído diretamente de `components/speed_sensor` da branch
`feat/speed-sensor`, commit `434ddd1ff0eba950d8a9e82c242244f1edec58cf`.
O driver mantém a captura original por interrupção GPIO, a seção crítica, o
serviço ISR em IRAM e as restrições de afinidade de núcleo. A única extensão
local é `period_available`, que indica se o último intervalo ainda está dentro
do timeout sem pulsos. Ela é separada de `available`, que representa velocidade
linear calibrada no componente original.

Dependências ESP-IDF: `esp_driver_gpio`, `esp_timer`, `heap` e `freertos`.
`CONFIG_ESP_TIMER_IN_IRAM=y` é obrigatório. Inicialização e remoção devem ser
executadas na tarefa/core que instalou o serviço GPIO ISR; a aplicação de
bancada inicializa o componente a partir da tarefa principal fixada no CPU0.

O componente não conhece o cartão SD nem executa conversões de RPM na ISR.
Consulte o README de `speed_sensor_validation` para configuração, CSV e
procedimento de ensaio.
