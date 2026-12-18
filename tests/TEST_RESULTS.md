# Результати тестування

`tests/test_core.cpp` — автономний набір перевірок на стандартній бібліотеці C++ та `<cassert>`, без зовнішнього тестового фреймворку. Він охоплює:

- `ThreadPool`: розмір пулу, понад 2000 задач, `wait_done()` як бар'єр, повільну та рекурсивно додану задачу;
- `InvertedIndex`: додавання й агрегацію частот, пошук, очищення, 6000 термінів і одночасні записи/читання у 8 потоках;
- `DatasetIndexer`: токенізацію через індексацію тимчасового набору файлів, регістр, пунктуацію, довжини термінів, порожній текст, текст без літер і слово без кінцевого розділювача.

## Підсумок

| Файл | Покриття рядків `gcov` | ThreadSanitizer |
|---|---:|---|
| `src/thread_pool.cpp` | **100.00%** | Чисто: повідомлень про `data race` або `deadlock` немає |
| `src/inverted_index.cpp` | **100.00%** | Чисто: повідомлень про `data race` або `deadlock` немає |
| `src/dataset_indexer.cpp` | **98.15%** | Чисто: повідомлень про `data race` або `deadlock` немає |

Покриття виміряне за виконуваними рядками (`Lines executed`) у `gcov`. Запуск набору доходить до кінця всіх інших перевірок, але завершується кодом `1` через дві регресійні перевірки, що виявляють поточну поведінку `DatasetIndexer`. Тому код `1` сам по собі не є повідомленням ThreadSanitizer; під час TSan-запуску діагностик санітайзера не було.

## Як відтворити перевірку (Linux / Docker)

З кореня репозиторію зберіть builder-образ проєкту:

```bash
docker build --target builder -t course-work-core-tests .
```

### Покриття `gcov`

Компіляція, запуск та збір звітів виконуються в одному контейнері, аби зберегти файли покриття між командами. Артефакти залишаються в `/tmp` контейнера, а не в робочому дереві:

```bash
docker run --rm \
  --mount "type=bind,source=$PWD,target=/work" \
  -w /tmp course-work-core-tests \
  bash -lc '
    set -e
    g++ -std=c++20 -pthread --coverage -I/work/src \
      /work/tests/test_core.cpp \
      /work/src/thread_pool.cpp \
      /work/src/inverted_index.cpp \
      /work/src/dataset_indexer.cpp \
      -o test_core_coverage

    set +e
    ./test_core_coverage
    test_status=$?
    set -e

    mkdir -p reports-thread reports-index reports-dataset
    cd reports-thread
    gcov -b -c -o /tmp/test_core_coverage-thread_pool.gcno /work/src/thread_pool.cpp
    cd ../reports-index
    gcov -b -c -o /tmp/test_core_coverage-inverted_index.gcno /work/src/inverted_index.cpp
    cd ../reports-dataset
    gcov -b -c -o /tmp/test_core_coverage-dataset_indexer.gcno /work/src/dataset_indexer.cpp

    echo "Test executable exit code: $test_status (1 очікується через відомі регресії)"
  '
```

### ThreadSanitizer

TSan перевірявся в Linux-контейнері. Це важливо для сумісності реалізації `std::shared_mutex`: нативний MinGW-запуск на Windows падав усередині свого runtime `shared_mutex`. Для цього Linux-оточення використовується `setarch -R`, щоб TSan міг стартувати з очікуваною картою адрес.

```bash
docker run --rm --security-opt seccomp=unconfined \
  --mount "type=bind,source=$PWD,target=/work" \
  -w /tmp course-work-core-tests \
  bash -lc '
    set -e
    g++ -std=c++20 -pthread -fsanitize=thread -g -O1 -fno-pie -no-pie \
      -I/work/src \
      /work/tests/test_core.cpp \
      /work/src/thread_pool.cpp \
      /work/src/inverted_index.cpp \
      /work/src/dataset_indexer.cpp \
      -o test_core_tsan

    set +e
    TSAN_OPTIONS=halt_on_error=1 timeout 60s setarch x86_64 -R ./test_core_tsan
    test_status=$?
    set -e

    echo "Test executable exit code: $test_status (1 очікується через відомі регресії)"
    test "$test_status" -eq 1
  '
```

Код `1` тут відповідає відомим регресійним перевіркам; `TSAN_OPTIONS=halt_on_error=1` завершує запуск із помилкою, якщо TSan виявить гонку.

## Відомі зауваження (регресійні перевірки)

- Стоп-слова (`the`, `and` тощо) наразі не відфільтровуються під час токенізації в `DatasetIndexer`.
- Під час сканування директорії індексуються всі звичайні файли, зокрема `.md`, а не лише `.txt`.

Ці перевірки залишені як регресійні; вихідні C++-модулі для цього звіту не змінювалися.
