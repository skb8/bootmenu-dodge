# Boot menu для OnePlus 13 (dodge)

Меню запускается из Android `boot.img` на базе Mu-Silicium. Оно сразу рисуется в верхней четверти экрана. Ниже сохраняется кадр, оставленный штатным ABL, включая логотип OnePlus. Заставка Mu-Silicium и загрузочные логи отключены. Ошибки выбранного действия показываются внутри панели, пока пользователь не нажмёт кнопку.

Через 10 секунд без нажатий меню запускает Android из соседнего `boot`. Первое нажатие кнопки отменяет автозапуск. Если автозагрузка завершится ошибкой, меню покажет её и будет ждать выбора.

| Кнопка | Действие |
| --- | --- |
| Громкость + / − | Выбор строки |
| Питание | Подтверждение |
| `..` в браузере | Родительский каталог, в корне — список томов |

## Сборка

Откройте [Actions](https://github.com/skb8/bootmenu-dodge/actions/workflows/build.yml) → **Build dodge boot.img** → **Run workflow**. В артефакте `bootmenu-dodge` находятся `boot.img`, его SHA-256 и SHA коммита Mu-Silicium. При каждом запуске сборка получает текущую вершину `main` [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) и использует ревизии подмодулей из этого коммита.

Для локальной сборки на Ubuntu 24.04:

```bash
sudo apt-get update
sudo apt-get install -y build-essential clang llvm lld gcc-aarch64-linux-gnu \
  binutils-aarch64-linux-gnu device-tree-compiler mono-devel nasm uuid-dev python3-venv
./build.sh
```

Результат сохраняется в `dist/boot.img`.

## Слоты и образы

Понадобится разблокированный загрузчик. Проверьте текущий слот командой `fastboot getvar current-slot` и сохраните копии штатных `boot_a` и `boot_b` до прошивки. Для первой проверки интерфейса можно временно загрузить `fastboot boot boot.img`, если эта команда поддерживается вашей версией ABL.

Например, при активном слоте `a` меню прошивается в `boot_a`, а рабочий Android `boot.img` **от прошивки активного слота** хранится в `boot_b`. При активном `b` схема зеркальная. Меню читает соседний `boot` как хранилище. Android получает DTB, параметр слота, vendor ramdisk и bootconfig от ABL текущего слота. При обновлении прошивки проверьте соответствие сохранённого образа активной системе.

- **Boot recovery** загружает `recovery_a` или `recovery_b` текущего слота и при необходимости ищет раздел `recovery`. Если в образе recovery отсутствует ядро, меню использует ядро из соседнего `boot`.
- **Boot temporary image from USB** показывает USB-тома FAT с каталогами и файлами `.img`. Поддерживаются Android boot header v3/v4 и ядра ARM64 в raw, gzip или legacy LZ4. Образ читается в память. Доступность флешки зависит от USB Host в UEFI. Для `dodge` Mu-Silicium сейчас помечает этот режим как неработающий. [Таблица поддержки Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium/blob/main/Status.md#oneplus-13)
- **System information** показывает модель, SoC, версию UEFI и текущий слот. Пункт **USB diagnostics** показывает, сколько UEFI обнаружила USB2-контроллеров, USB-интерфейсов, USB-дескрипторов Block I/O и FAT-томов. Подключите флешку до входа в диагностику или выберите **Rescan USB** после подключения.
- **Reboot / power off** открывает выбор действия с отдельным подтверждением.

Загрузка Android и recovery зависит от параметров, которые передаёт штатный ABL конкретной прошивки. Сборка проверяет формат выходного образа. Работу на физическом OnePlus 13 нужно подтвердить отдельно.
