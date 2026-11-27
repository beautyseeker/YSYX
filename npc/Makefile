.PHONY: perf perf_clean
perf:
	python3 scripts/perf.py

# 清理运行产物，保留 perf_record.tsv 和 perf_runs/.gitignore。
perf_clean:
	rm -rf ../simenv/perf_runs/* ../simenv/perf_runs/.lock
