-- Queries for the port's separate traced render. Each one must return a row.
-- They read the slices this plug-in records today. It does not enable Pulp's
-- GPU audio tracing, so a capture holds no GPU submission or completion slice.

SELECT category, name, COUNT(*) AS slices, ROUND(SUM(dur) / 1e6, 3) AS total_ms,
       ROUND(AVG(dur) / 1e6, 4) AS mean_ms, ROUND(MAX(dur) / 1e6, 4) AS worst_ms
FROM slice
GROUP BY category, name
ORDER BY total_ms DESC;

-- The CPU copy of the model that the GPU path keeps ready, once per block.
SELECT name, COUNT(*) AS blocks, ROUND(AVG(dur) / 1e3, 1) AS mean_us,
       ROUND(MAX(dur) / 1e3, 1) AS worst_us
FROM slice
WHERE category = 'gpu' AND name = 'tone3000_nam_cpu_shadow'
GROUP BY name;

SELECT name, ts, dur
FROM slice
WHERE category = 'lifecycle' AND dur > 0
ORDER BY dur DESC
LIMIT 20;

SELECT track_id, name, COUNT(*) AS slices, ROUND(SUM(dur) / 1e6, 3) AS total_ms
FROM slice
GROUP BY track_id, name
ORDER BY track_id, total_ms DESC;
