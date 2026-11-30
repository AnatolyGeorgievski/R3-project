# полотенце · geolab/miner · тест

Копия: `/archive/gpu-ferry-850/2026-11-15/windows-pull/20261027/Projects/miner`.
Список, не таблица. Вложенный пункт — каталог внутри верхнего. Колонки: `имя | титул | теги`.
Титулы и теги те же, что были в плоских строках.

# настройки lucien
k1: 1.2
b: 0.75

# проект geolab/miner | прошивка майнера и платы на GD32 и STM32 | miner, firmware, hal

- doc | документы и конструкторская документация | doc, кд
  - models | модели к документам | doc, model
  - КД | конструкторская документация, без росписи деталей | кд
- firmware | прошивка: платы, драйверы, ядро | firmware
  - dap | отладчик DAP | dap
  - device | старт и скрипт памяти платы | device, startup
    - ev31dbg | плата отладки EV31 | gd32, c103
    - gb31ncu3 | плата gb31ncu3 | device
    - oxymer | плата oxymer | gd32, e103
    - sh29daplink | DAPLink на GD32E103 | gd32, daplink
    - start_e231 | старт GD32E231 | gd32, e231
    - start_e530 | старт GD32E50 | gd32, e50
    - start_g474 | старт STM32G474 | stm32, g474
    - startup | общие стартовые файлы | startup
  - hal | пакеты драйверов контроллеров | hal
    - CMSIS | заголовки CMSIS, без include и svd | cmsis
    - GD32C10X | драйверы GD32C10x | gd32
    - GD32C11X | драйверы GD32C11x | gd32
    - GD32E10X | драйверы GD32E10x | gd32
    - GD32E23X | драйверы GD32E23x | gd32
    - GD32E50X | драйверы GD32E50x | gd32
    - GD32F1X0 | драйверы GD32F1x0 | gd32
    - GD32F3X0 | драйверы GD32F3x0 | gd32
    - GD32F4XX | драйверы GD32F4xx | gd32
    - STM32F03X | драйверы STM32F03x | stm32
    - STM32F0XX | драйверы STM32F0 | stm32
    - STM32F100 | драйверы STM32F100 | stm32
    - STM32F3XX | драйверы STM32F3 | stm32
    - STM32F4XX | драйверы STM32F4 | stm32
    - STM32F7XX | драйверы STM32F7 | stm32
    - STM32G4XX | драйверы STM32G4 | stm32
    - STM32H7XX | драйверы STM32H7 | stm32
    - STM32L4XX | драйверы STM32L4 | stm32
  - lib | библиотека сборки прошивки | lib
    - CORTEXM4F | ядро Cortex-M4F | cortex
  - r3core | ядро R3 в прошивке, без вложенных arpa и sys | r3core
  - svd | описания регистров | svd
  - usbfs | стек USB device | usb
- images | снимки прошивок майнеров | image
  - S19J | образ S19J | s19
  - S19XP | образ S19XP | s19
  - WhatsminerKF1960 | образ Whatsminer KF1960 | whatsminer
  - WhatsminerKF1968 | образ Whatsminer KF1968 | whatsminer
- pcb | печатные платы | pcb
  - geolight-2x6 | плата geolight 2x6 | pcb
  - hb1362ak | плата hb1362ak | pcb
  - hb1366ag | плата hb1366ag | pcb
  - ls-module | плата ls-module | pcb
  - pdf | чертежи плат | pdf, pcb
  - stencil-80x80 | трафарет 80x80 | stencil
- pdf | паспорта микросхем | pdf
- src | исходники рядом с прошивкой | src
  - opencl | исходники OpenCL | opencl
  - test | тесты | test
  - Чуждое | чужой код, вынесен отдельно | чужое
- distrib | поставляемые архивы библиотек, не дерево исходников | distrib
