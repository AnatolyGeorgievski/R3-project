# Карточка. POSIX

<tags>r3-lib, posix, syscall</tags>

Раздел сочинения: переносимый интерфейс. Контракт файла: `R3-lib/src/r3_unistd.c`. Метод: `R3-lib/docs/канон.md`, раздел POSIX.

Каждую функцию POSIX я сверяю до правки.

1. Имя `SYS_` есть в таблице цели: x86_64, aarch64, riscv64.
2. Число совпало с ядром. x86_64 — `asm/unistd_64.h`. aarch64 и riscv64 — `asm-generic/unistd.h` и musl `bits/syscall.h` кросса.
3. Порядок аргументов тот же, что у musl `syscall()` и у `SYSCALL_DEFINE`.

Таблицу в карточку не копирую. Пример: `SYS_linkat` 265 и 37, `SYS_renameat2` 316 и 276.

На riscv64 входа `SYS_renameat` нет. `renameat` зовёт `renameat2` с флагом 0.

Готово: для нового вызова названы три числа или сказано, какого входа нет, и аргументы легли в том же порядке.
