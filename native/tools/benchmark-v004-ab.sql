-- Perfetto queries for the port's PULP_TRACE_PATH traces.
-- The original plug-in has no trace marks. Its host-side process-call marks
-- should be imported into the same track and filtered by source='upstream'.
SELECT name, COUNT(*) AS slices, ROUND(AVG(dur) / 1e6, 3) AS mean_ms,
       ROUND(MAX(dur) / 1e6, 3) AS worst_ms
FROM slice
WHERE track_id IN (SELECT id FROM track WHERE name LIKE '%audio%'
                   OR name LIKE '%TONE3000%')
GROUP BY name
ORDER BY worst_ms DESC
LIMIT 50;

SELECT ts, dur, name, track_id
FROM slice
WHERE dur = (SELECT MAX(dur) FROM slice)
ORDER BY ts DESC;

SELECT process.name, thread.name, SUM(slice.dur) AS total_dur
FROM slice
JOIN thread_track AS thread ON thread.id = slice.track_id
JOIN process_track AS process ON process.id = thread.upid
GROUP BY process.name, thread.name
ORDER BY total_dur DESC
LIMIT 50;
