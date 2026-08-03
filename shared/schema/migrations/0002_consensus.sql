-- Wires up real A4 redundant consensus (§2 A4, §7.4 reputation tiebreak).
-- Previously each tile got exactly one render_task row and a lone worker's
-- submission was trusted directly — fine for a single-worker smoke test,
-- not what the spec actually calls for: "same tile routed to two
-- independent random workers."

-- Two render_task rows sharing a tile_group_id are the two replicas of the
-- same (shader_id, tile) routed to two different workers. Defaults to a
-- fresh UUID per row so existing single-replica rows from 0001 stay valid
-- (each is its own unrelated group of one).
ALTER TABLE render_tasks ADD COLUMN tile_group_id UUID NOT NULL DEFAULT gen_random_uuid();
CREATE INDEX idx_render_tasks_tile_group ON render_tasks(tile_group_id);

-- Holds a worker's submitted pixels until the sibling replica also submits,
-- at which point server::verify::compare_submissions runs and this can be
-- cleared. NULL until first submission.
ALTER TABLE render_tasks ADD COLUMN pixels_base64 TEXT;

-- §7.4: "a reputation score per worker, built from historical consensus
-- agreement rate." Tracked as a plain agreements/total ratio rather than an
-- ad-hoc +/- adjustment, so the number means what the plan says it means.
-- reputation_score (added in 0001) is recomputed from these on every
-- resolved comparison; untouched (stays at its 1.0 default) until a
-- worker's first resolved comparison.
ALTER TABLE workers ADD COLUMN consensus_agreements BIGINT NOT NULL DEFAULT 0;
ALTER TABLE workers ADD COLUMN consensus_total BIGINT NOT NULL DEFAULT 0;
