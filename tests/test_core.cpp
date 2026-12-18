#include "dataset_indexer.h"
#include "inverted_index.h"
#include "thread_pool.h"

#include <cassert>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

size_t frequency_for(const std::vector<Posting>& postings, const std::string& doc_id) {
    for (const Posting& posting : postings) {
        if (posting.doc_id == doc_id) {
            return posting.term_frequency;
        }
    }
    return 0;
}

void test_thread_pool() {
    ThreadPool pool(4);
    assert(pool.size() == 4);

    std::atomic<size_t> completed{0};
    for (size_t i = 0; i < 2000; ++i) {
        pool.enqueue([&completed] {
            completed.fetch_add(1, std::memory_order_relaxed);
        });
    }
    pool.wait_done();
    assert(completed.load(std::memory_order_relaxed) == 2000);

    std::atomic<bool> slow_task_finished{false};
    pool.enqueue([&slow_task_finished] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        slow_task_finished.store(true, std::memory_order_release);
    });
    pool.wait_done();
    assert(slow_task_finished.load(std::memory_order_acquire));

    ThreadPool single_worker(1);
    std::atomic<size_t> recursive_tasks{0};
    std::function<void()> enqueue_next;
    enqueue_next = [&single_worker, &recursive_tasks, &enqueue_next] {
        const size_t count = recursive_tasks.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count < 1000) {
            single_worker.enqueue(enqueue_next);
        }
    };
    single_worker.enqueue(enqueue_next);
    single_worker.wait_done();
    assert(recursive_tasks.load(std::memory_order_relaxed) == 1000);
}

void test_inverted_index_basic_and_large_set() {
    InvertedIndex index(31);

    index.add("alpha", "doc-a");
    index.add("alpha", "doc-a", 2);
    index.add("alpha", "doc-b", 4);
    index.add("beta", "doc-a", 3);
    index.add("", "doc-a");
    index.add("ignored", "", 1);
    index.add("ignored", "doc-a", 0);

    const std::vector<Posting> alpha = index.get_postings("alpha");
    assert(alpha.size() == 2);
    assert(frequency_for(alpha, "doc-a") == 3);
    assert(frequency_for(alpha, "doc-b") == 4);
    assert(index.get_postings("missing").empty());
    assert(index.get_postings("").empty());
    assert(index.total_terms() == 2);

    for (size_t i = 0; i < 6000; ++i) {
        index.add("term-" + std::to_string(i), "large-set-doc");
    }
    assert(index.total_terms() == 6002);
    assert(frequency_for(index.get_postings("term-0"), "large-set-doc") == 1);
    assert(frequency_for(index.get_postings("term-5999"), "large-set-doc") == 1);

    index.clear();
    assert(index.total_terms() == 0);
    assert(index.get_postings("alpha").empty());
}

void test_inverted_index_concurrent_access() {
    constexpr size_t writer_count = 8;
    constexpr size_t writes_per_thread = 1200;

    InvertedIndex index(64);
    std::atomic<bool> start{false};
    std::atomic<size_t> writers_finished{0};
    std::atomic<size_t> reader_operations{0};
    std::vector<std::thread> threads;

    for (size_t reader = 0; reader < 2; ++reader) {
        threads.emplace_back([&] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            do {
                const std::vector<Posting> hot = index.get_postings("hot-key");
                (void)hot;
                (void)index.get_postings("not-yet-added");
                (void)index.total_terms();
                reader_operations.fetch_add(1, std::memory_order_relaxed);
            } while (writers_finished.load(std::memory_order_acquire) != writer_count);
        });
    }

    for (size_t writer = 0; writer < writer_count; ++writer) {
        threads.emplace_back([&, writer] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (size_t i = 0; i < writes_per_thread; ++i) {
                index.add("hot-key", "writer-" + std::to_string(writer));
                index.add("unique-" + std::to_string(writer) + "-" + std::to_string(i),
                          "unique-doc");
            }
            writers_finished.fetch_add(1, std::memory_order_release);
        });
    }

    start.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    const std::vector<Posting> hot = index.get_postings("hot-key");
    assert(hot.size() == writer_count);
    for (size_t writer = 0; writer < writer_count; ++writer) {
        assert(frequency_for(hot, "writer-" + std::to_string(writer)) == writes_per_thread);
    }
    assert(index.total_terms() == writer_count * writes_per_thread + 1);
    assert(reader_operations.load(std::memory_order_relaxed) > 0);
}

void write_file(const std::filesystem::path& path, const std::string& contents) {
    std::ofstream file(path);
    assert(file.is_open());
    file << contents;
    assert(file.good());
}

bool test_dataset_indexer_and_record_regressions() {
    namespace fs = std::filesystem;

    const fs::path directory =
        fs::temp_directory_path() /
        ("course_work_parallel_computing_tests_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(directory / "nested");

    const std::string thirty_chars(30, 'a');
    const std::string thirty_one_chars(31, 'b');
    write_file(directory / "core.txt",
               "MiXeD! a I 7 xY " + thirty_chars + " " + thirty_one_chars +
                   " finalword the and");
    write_file(directory / "nested" / "repeat.txt", "repeat repeat tokenatend");
    write_file(directory / "empty.txt", "");
    write_file(directory / "symbols.txt", "123 !!! _-");
    write_file(directory / "notes.md", "notxttoken");

    InvertedIndex index;
    const IndexingStats stats = DatasetIndexer::index_directory(directory.string(), index, 3);

    assert(stats.threads_used == 3);
    assert(stats.total_terms == index.total_terms());
    assert(frequency_for(index.get_postings("mixed"), "core.txt") == 1);
    assert(frequency_for(index.get_postings("xy"), "core.txt") == 1);
    assert(frequency_for(index.get_postings(thirty_chars), "core.txt") == 1);
    assert(index.get_postings(thirty_one_chars).empty());
    assert(frequency_for(index.get_postings("finalword"), "core.txt") == 1);
    assert(frequency_for(index.get_postings("repeat"), "repeat.txt") == 2);
    assert(frequency_for(index.get_postings("tokenatend"), "repeat.txt") == 1);
    assert(index.get_postings("123").empty());

    const bool stop_words_filtered =
        index.get_postings("the").empty() && index.get_postings("and").empty();
    const bool non_txt_ignored =
        stats.documents_indexed == 4 && index.get_postings("notxttoken").empty();

    fs::remove_all(directory);

    InvertedIndex missing_directory_index;
    const IndexingStats missing_stats =
        DatasetIndexer::index_directory((directory / "does-not-exist").string(),
                                        missing_directory_index, 1);
    assert(missing_stats.documents_indexed == 0);
    assert(missing_stats.total_terms == 0);
    assert(missing_stats.threads_used == 1);

    if (!stop_words_filtered || !non_txt_ignored) {
        std::cerr << "Regression expectations failed: stop words filtered="
                  << stop_words_filtered << ", non-.txt files ignored="
                  << non_txt_ignored << '\n';
        return false;
    }
    return true;
}

}  // namespace

int main() {
    std::cout << "ThreadPool tests..." << std::endl;
    test_thread_pool();
    std::cout << "InvertedIndex basic and large-set tests..." << std::endl;
    test_inverted_index_basic_and_large_set();
    std::cout << "InvertedIndex concurrency tests..." << std::endl;
    test_inverted_index_concurrent_access();
    std::cout << "DatasetIndexer tests..." << std::endl;
    if (!test_dataset_indexer_and_record_regressions()) {
        return 1;
    }
    std::cout << "All supported-behavior checks passed." << std::endl;
}
