-- Run once per fresh database after MemoryToolBase::initializeDatabase().
INSERT INTO memories (memory_id, content, source_type, source_id, created_at_utc)
VALUES
  ('uml-01', 'CS202-UML estimated_minutes=100 actual_minutes=90',
   'course', 'CS202-UML', '2026-11-20T03:00:00Z'),
  ('uml-02', 'CS202-UML estimated_minutes=120 actual_minutes=150',
   'course', 'CS202-UML', '2026-12-02T03:00:00Z');
