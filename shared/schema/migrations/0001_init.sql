-- Core schema per master_plan_1.md §3, with the gaps the plan itself flags
-- (missing FAILED/DISPUTED path on render_tasks, missing curation_reviews)
-- filled in, plus the minimum additions needed to make A5's "100% of a
-- folder's tasks reached SUCCESS" and A4's worker-tier/reputation logic
-- actually implementable.

CREATE TYPE shader_status AS ENUM ('PENDING_RENDER', 'PROCESSING', 'COMPLETED', 'FAILED');
CREATE TYPE render_task_status AS ENUM ('QUEUED', 'ASSIGNED', 'VERIFYING', 'SUCCESS', 'FAILED', 'DISPUTED');
CREATE TYPE folder_status AS ENUM ('OPEN', 'PROCESSING', 'SETTLED', 'DISPUTED');
CREATE TYPE payout_status AS ENUM ('PENDING', 'PAID');
CREATE TYPE curation_outcome AS ENUM ('GOOD', 'BAD');

-- Job-folder grouping. The original spec's pps_payout_ledger.folder_id has
-- no home table to reference; a folder is the upload unit that shaders_pool
-- and render_tasks need to be grouped by so A5 can check "100% of this
-- folder's tasks are SUCCESS" and A6 knows what to stitch together.
CREATE TABLE job_folders (
    folder_id           UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    creator_address      VARCHAR(42)      NOT NULL, -- see note below on address sizing
    created_at           TIMESTAMPTZ      NOT NULL DEFAULT now()
);

-- shaders_pool
CREATE TABLE shaders_pool (
    shader_id         UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    folder_id         UUID             NOT NULL REFERENCES job_folders(folder_id),
    creator_address   VARCHAR(42)      NOT NULL, -- CPU miner wallet
    glsl_source       TEXT             NOT NULL,
    status            shader_status    NOT NULL DEFAULT 'PENDING_RENDER',
    created_at        TIMESTAMPTZ      NOT NULL DEFAULT now()
);

CREATE INDEX idx_shaders_pool_folder ON shaders_pool(folder_id);
CREATE INDEX idx_shaders_pool_creator ON shaders_pool(creator_address);

-- render_tasks
CREATE TABLE render_tasks (
    task_id           UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    shader_id         UUID             NOT NULL REFERENCES shaders_pool(shader_id),
    tile_x1           INTEGER          NOT NULL,
    tile_y1           INTEGER          NOT NULL,
    tile_x2           INTEGER          NOT NULL,
    tile_y2           INTEGER          NOT NULL,
    assigned_worker   VARCHAR(42),                 -- GPU miner wallet
    status            render_task_status NOT NULL DEFAULT 'QUEUED',
    timeout_clock     TIMESTAMPTZ,
    step_count        BIGINT,                      -- raymarch step-count metadata, for consensus compare
    created_at        TIMESTAMPTZ      NOT NULL DEFAULT now()
);

CREATE INDEX idx_render_tasks_shader ON render_tasks(shader_id);
CREATE INDEX idx_render_tasks_status ON render_tasks(status);
CREATE INDEX idx_render_tasks_worker ON render_tasks(assigned_worker);

-- pps_payout_ledger
CREATE TABLE pps_payout_ledger (
    payout_id             UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    folder_id             UUID             NOT NULL REFERENCES job_folders(folder_id),
    cpu_creator_address   VARCHAR(42)      NOT NULL,
    cpu_royalty_amount    NUMERIC(36, 18)  NOT NULL,
    total_gpu_shares_pool BIGINT           NOT NULL DEFAULT 0,
    folder_status         folder_status    NOT NULL DEFAULT 'OPEN',
    created_at            TIMESTAMPTZ      NOT NULL DEFAULT now()
);

CREATE INDEX idx_pps_payout_ledger_folder ON pps_payout_ledger(folder_id);

-- gpu_share_ledger
-- valid_shares_contributed widened from the spec's INT to BIGINT: at
-- Pixel_Count * Average_Raymarching_Steps_Cleared, a single 4K tile with a
-- few hundred average steps already approaches INT32 range, and folder-level
-- accumulation would overflow it outright.
CREATE TABLE gpu_share_ledger (
    share_id                 UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    payout_id                UUID             NOT NULL REFERENCES pps_payout_ledger(payout_id),
    gpu_worker_address       VARCHAR(42)      NOT NULL,
    valid_shares_contributed BIGINT           NOT NULL,
    payout_status            payout_status    NOT NULL DEFAULT 'PENDING',
    created_at               TIMESTAMPTZ      NOT NULL DEFAULT now()
);

CREATE INDEX idx_gpu_share_ledger_payout ON gpu_share_ledger(payout_id);
CREATE INDEX idx_gpu_share_ledger_worker ON gpu_share_ledger(gpu_worker_address);

-- curation_reviews (§7.3)
CREATE TABLE curation_reviews (
    review_id      UUID PRIMARY KEY DEFAULT gen_random_uuid(),
    shader_id      UUID             NOT NULL REFERENCES shaders_pool(shader_id),
    curator_id     VARCHAR(42)      NOT NULL,
    quality_score  SMALLINT         NOT NULL CHECK (quality_score BETWEEN 0 AND 10),
    outcome        curation_outcome NOT NULL,
    reviewed_at    TIMESTAMPTZ      NOT NULL DEFAULT now()
);

CREATE INDEX idx_curation_reviews_shader ON curation_reviews(shader_id);

-- wallet_blacklist (§4): blacklisted creator addresses reject at ingestion,
-- not just at payout time. Populated by A5's junk-folder penalty and any
-- manual moderation action.
CREATE TABLE wallet_blacklist (
    wallet_address  VARCHAR(42) PRIMARY KEY,
    reason          TEXT,
    blacklisted_at  TIMESTAMPTZ NOT NULL DEFAULT now()
);

-- workers — needed for A4's capability-tier assignment (§7.5) and the
-- reputation score that feeds both the §7.4 tiebreak and §7.2 stake/slash.
-- Not in the original spec's table list but referenced by name throughout §2.
CREATE TABLE workers (
    wallet_address     VARCHAR(42) PRIMARY KEY,
    capability_tier    SMALLINT    NOT NULL DEFAULT 1,
    reputation_score   NUMERIC(5, 4) NOT NULL DEFAULT 1.0000,
    client_version     VARCHAR(32),
    last_seen_at       TIMESTAMPTZ,
    created_at         TIMESTAMPTZ NOT NULL DEFAULT now()
);

-- NOTE on VARCHAR(42): carried over from the original spec (0x + 40 hex
-- chars, Ethereum-style). B1 (Track B) has not finalized this network's real
-- wallet/address format yet — ST33/SE050 + secp256k1 doesn't automatically
-- imply Ethereum-style addressing. Treat this column size as provisional;
-- a mismatch once B1 settles means a migration, per master_plan_1.md §3.
