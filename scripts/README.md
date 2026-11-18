# 脚本说明

## import_historical_gold.py

导入公开日线到 `daily_bars`（带 `unit` 字段）。

**库路径优先级：**

1. `--db` 完整路径  
2. 客户端 ini 中 `databaseDir`（`%APPDATA%\GoldPriceBarLite\GoldPriceBarLite.ini`）  
3. 默认 `%APPDATA%\GoldPriceBarLite\GoldPriceBarLite\gold_extremes.db`  

```bat
python scripts\import_historical_gold.py --min-year 1990 --source gj
python scripts\import_historical_gold.py --to-cny-g --fx 7.25 --source zs
```

- `gj` + 默认：`unit=USD/oz`  
- `--to-cny-g`：换算为约元/克，`unit=CNY/g`  

Stooq 常需 apikey（2026+）：`--prefer both --stooq-apikey KEY`

## deploy_deps.bat

调用仓库根目录 `deploy.bat`，向 exe 旁部署 Qt DLL。

## backtest_and_train.py

读取 `gold_extremes.db` 执行 Walk-Forward 回测、HAR-RV + 在线共形分位数校准审计、48 桶分时波动率曲线分析与 `forecast_logs` 实盘命中率/PICP/Winkler 评分审计：

```bat
python scripts\backtest_and_train.py --source zs
python scripts\backtest_and_train.py --source gj --fee-rate 0.0 --train-lgbm
```

## 数据与日志核查脚本 (Diagnostic / Check Scripts)

- `check_1349.py`: 检索应用日志中特定时段 (13:47~13:50) 的日志记录
- `check_log.py`: 检索应用日志中交易决策、止损与买卖操作等关键信息
- `check_forecasts.py`: 查询推演记录表 `forecast_logs` 预测高低价及催化剂
- `check_forecasts_1214.py`: 查询指定时段推演记录及简报
- `check_minute_bars.py`: 验证分钟级 K 线数据 `minute_bars`
- `check_samples.py`: 检查日内分时样本 `intraday_samples` 价格分布与极值
- `check_samples_ts.py`: 检查指定交易日分时采样序列及时间戳
- `check_schema.py`: 验证 `forecast_logs` 表结构及最新推演记录
- `query_trades.py`: 查询模拟交易记录表 `simulated_trades` 明细

