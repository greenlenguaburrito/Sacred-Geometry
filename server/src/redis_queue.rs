use redis::aio::ConnectionManager;
use redis::AsyncCommands;
use uuid::Uuid;

const QUEUE_KEY: &str = "render_pool:queued_tasks";

pub async fn connect(redis_url: &str) -> anyhow::Result<ConnectionManager> {
    let client = redis::Client::open(redis_url)?;
    let manager = ConnectionManager::new(client).await?;
    Ok(manager)
}

/// Push a newly-queued task id to the front-of-line-eligible list (A3).
pub async fn push_task(conn: &mut ConnectionManager, task_id: Uuid) -> anyhow::Result<()> {
    conn.lpush::<_, _, ()>(QUEUE_KEY, task_id.to_string()).await?;
    Ok(())
}

/// A timed-out task jumps to the front of the buffer (A4 failover daemon).
pub async fn requeue_at_front(conn: &mut ConnectionManager, task_id: Uuid) -> anyhow::Result<()> {
    conn.rpush::<_, _, ()>(QUEUE_KEY, task_id.to_string()).await?;
    Ok(())
}

/// Pop the next task id for a worker to pull (A4 poll).
pub async fn pop_task(conn: &mut ConnectionManager) -> anyhow::Result<Option<Uuid>> {
    let raw: Option<String> = conn.rpop(QUEUE_KEY, None).await?;
    Ok(raw.and_then(|s| Uuid::parse_str(&s).ok()))
}
