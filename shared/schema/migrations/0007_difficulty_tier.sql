-- §7.5 tiered task routing: route a tile's real difficulty (pixel area *
-- shader complexity -- independent of the overall image's resolution, a
-- 256x256 tile costs the same whether it's cut from a 2048x2048 image or
-- a 16384x16384 one) to workers whose registered capability_tier can
-- actually handle it, so a weak GPU never gets stuck on a tile sized for
-- a dedicated rig. Stored per render_task (like tile bounds already are,
-- not per-shader) so a failure-retry or tiebreak-discard replica can just
-- copy the value forward instead of re-deriving it.
ALTER TABLE render_tasks ADD COLUMN difficulty_tier SMALLINT NOT NULL DEFAULT 1;
