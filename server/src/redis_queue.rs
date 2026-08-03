use redis::aio::ConnectionManager;
use redis::AsyncCommands;
use uuid::Uuid;

fn queue_key(tier: i16) -> String {
    format!("render_pool:queued_tasks:tier{tier}")
}

pub async fn connect(redis_url: &str) -> anyhow::Result<ConnectionManager> {
    let client = redis::Client::open(redis_url)?;
    let manager = ConnectionManager::new(client).await?;
    Ok(manager)
}

/// Push a newly-queued task id to its difficulty tier's list (A3, §7.5
/// tiered routing — see `pop_task`'s doc comment for the routing rule).
pub async fn push_task(conn: &mut ConnectionManager, task_id: Uuid, tier: i16) -> anyhow::Result<()> {
    conn.lpush::<_, _, ()>(queue_key(tier), task_id.to_string()).await?;
    Ok(())
}

/// A timed-out task jumps to the front of its own tier's buffer (A4
/// failover daemon) — same tier it was already routed to, not tier 1.
pub async fn requeue_at_front(conn: &mut ConnectionManager, task_id: Uuid, tier: i16) -> anyhow::Result<()> {
    conn.rpush::<_, _, ()>(queue_key(tier), task_id.to_string()).await?;
    Ok(())
}

/// Pop the next task for a worker whose tier is capped at `max_tier`. Tries
/// `max_tier` first, then falls back to easier tiers so a strong worker
/// never sits idle while only easy work is queued — but never reaches
/// upward into a harder tier, which is the actual point of tiering (§7.5):
/// a weak GPU must never be handed a tile sized for a dedicated rig.
/// Returns which tier the task actually came from, since a caller that
/// rejects it (e.g. poll()'s self-collision guard) needs that to requeue
/// it correctly — and, on rejection, should retry with `max_tier` capped
/// to one below whatever came back, or a tier whose only queued item is
/// the caller's own stuck sibling would just be handed back every time,
/// never actually falling through to easier work within one poll call.
pub async fn pop_task(conn: &mut ConnectionManager, max_tier: i16) -> anyhow::Result<Option<(Uuid, i16)>> {
    for tier in (1..=max_tier).rev() {
        let raw: Option<String> = conn.rpop(queue_key(tier), None).await?;
        if let Some(s) = raw {
            if let Ok(id) = Uuid::parse_str(&s) {
                return Ok(Some((id, tier)));
            }
        }
    }
    Ok(None)
}
