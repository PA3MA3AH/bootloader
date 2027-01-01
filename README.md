# CoreForge 1.0

CoreForge (CFOS) — консольная однопроцессорная ОС для x86-64 с загрузчиком
UEFI, собственным ядром и пользовательскими программами ELF64. Проверяемая
конфигурация — QEMU q35, TCG, OVMF, процессор `max`. Профиль по умолчанию
даёт локальный доступ root и отладочную оболочку ядра по F5. Для экспериментов
с правами и входом по паролю есть отдельный профиль `make run-users`.

## Запуск в QEMU

На Linux нужны Make, Clang, LLD, llvm-ar, NASM, Python 3, dosfstools,
e2fsprogs, qemu-system-x86_64 и OVMF. Для тестов на хосте нужны также
библиотеки ASan и UBSan для Clang. В корне проекта:

```sh
make -j5 install-image
make run-image
```

`install-image` создаёт **новый** файл `build/coreforge.img`. Если такой
файл уже существует, выбери другое имя через `IMAGE=build/new.img` для
обеих команд. `run-image` использует временный снимок: изменения пропадут
при выходе. Не путай с `make run`, который может подключить `disk.img`
на запись. Виртуальная машина использует собственную копию переменных OVMF.

По умолчанию пути к OVMF соответствуют Arch Linux. Для Ubuntu 24.04 перед
запуском задай пути:

```sh
export MAKEFLAGS="OVMF_CODE=/usr/share/OVMF/OVMF_CODE_4M.fd OVMF_VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd"
```

## Внутри CFOS

`help` показывает команды оболочки. `uname` печатает версию, `cat /proc/abi`
показывает ABI и лимиты. `dmesg`, `ps`, `free`, `cat /proc/pci` и
`cat /proc/faults` помогают проверить загрузку и работу системы.

```
cd /sd0p1
echo 'int main(void) { return 42; }' > hello.c
cc hello.c -o hello.elf
./hello.elf
echo $?
```

В установочном образе `/sd0p1` — раздел данных, `/sd0p2` — загрузочный
раздел. Оставь его без изменений для последующих обновлений. Встроенные
утилиты доступны в `/system`. В `make run-net` используется отдельный
системный диск и e1000: начни с `net dhcp`, затем `ping 10.0.2.2`.

## Проверка и сборка релиза

```sh
python3 scripts/check_version.py
make run-image IMAGE=build/verified/1.0/coreforge.img
```

В `build/verified/1.0/` будут образы `coreforge.img` (0°) и
`coreforge-180.img` (180° с первого кадра ядра), `BOOTX64.EFI`,
`KERNEL.ELF`, `kernel-180.elf`, `cc.elf`, `sdk.tar`, `checks.log` и
`SHA256SUMS`. Образы в этой папке пересобираются при повторной проверке.
Для постоянных данных используй отдельную копию. Меню UEFI не поворачивается.

Для внешней сборки распакуй `sdk.tar` в отдельную папку, помести туда
`app.c` с функцией `main` и выполни в этой папке:

```sh
clang -target x86_64-unknown-none-elf -ffreestanding -fno-stack-protector \
  -fno-pic -mno-red-zone -mcmodel=large -Iinclude -c app.c
ld.lld -static -nostdlib -z max-page-size=0x1000 -T lib/user.ld \
  -o app.elf lib/crt0.o app.o lib/libc.a lib/libm.a
```

* [Версии, тесты, установка, обновление и откат](RELEASES.md)
* [ABI x86-64 и общие структуры](common/cfos_abi.h)
* [Заголовки пользовательских программ](user/include/)
* [История разработки и отладки](ANALYSIS_AND_FIXES.md)

CFOS использует собственный ABI. Для неё программы нужно собирать заново.
Поддерживаются FAT32, ext2, tmpfs, AHCI, базовый NVMe, PS/2, USB HID Boot
Keyboard через xHCI и IPv4. RTL8125B rev 05 экспериментальный. Сборка для
реального компьютера требует отдельной проверки на конкретном оборудовании.
Для хранения единственной копии важных данных используй другую систему.
