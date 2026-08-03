-- §7.2 Sybil resistance: stake + slash.
--
-- Staking is opt-in, not a gate on participation — a brand-new worker has
-- zero token balance (tokens are minted on verified render volume, §7.1),
-- so requiring stake up front would make cold-start impossible. Instead:
-- unstaked workers participate normally (subject to the existing §7.4
-- reputation tiebreak); staked workers additionally earn uptime rewards
-- and expose real value to slashing on confirmed misbehavior.
CREATE TYPE stake_status AS ENUM ('ACTIVE', 'UNSTAKING', 'WITHDRAWN');

CREATE TABLE worker_stakes (
    wallet_address       VARCHAR(42) PRIMARY KEY,
    staked_amount        NUMERIC(36, 18) NOT NULL DEFAULT 0,
    status               stake_status NOT NULL DEFAULT 'ACTIVE',
    -- Confirmed misbehavior is a pattern (§7.2: "tolerance for legitimate
    -- hardware flakiness vs. deliberate fabrication looks identical from
    -- the server's point of view without a pattern threshold") — strikes
    -- accumulate on lost reputation tiebreaks, slashing fires once they
    -- cross governance's slash_strike_threshold, then reset to 0.
    slash_strikes        INT NOT NULL DEFAULT 0,
    -- Set when an unstake is requested; withdrawal only finalizes after
    -- governance's unstake_cooldown_secs has passed, so a worker can't
    -- misbehave and exit before a slash lands. Still slashable while
    -- UNSTAKING, only exempt once WITHDRAWN.
    unstake_requested_at TIMESTAMPTZ,
    created_at            TIMESTAMPTZ NOT NULL DEFAULT now()
);
