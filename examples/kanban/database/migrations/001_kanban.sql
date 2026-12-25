CREATE TABLE users (
  id INTEGER PRIMARY KEY, name TEXT NOT NULL, email TEXT NOT NULL UNIQUE, role TEXT NOT NULL DEFAULT 'member',
  color TEXT NOT NULL DEFAULT '#6366f1', password_hash TEXT NOT NULL DEFAULT ''
);
CREATE TABLE columns (id INTEGER PRIMARY KEY, name TEXT NOT NULL, color TEXT NOT NULL, most INTEGER NOT NULL DEFAULT 0, position INTEGER NOT NULL, is_done INTEGER NOT NULL DEFAULT 0);
CREATE TABLE tasks (
  id INTEGER PRIMARY KEY, column_id INTEGER NOT NULL REFERENCES columns(id), title TEXT NOT NULL, about TEXT NOT NULL DEFAULT '',
  priority TEXT NOT NULL DEFAULT 'Medium', points INTEGER NOT NULL DEFAULT 3, user_id INTEGER REFERENCES users(id),
  due TEXT NOT NULL DEFAULT '', position INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX tasks_of_a_column ON tasks (column_id, position);
CREATE TABLE comments (id INTEGER PRIMARY KEY, task_id INTEGER NOT NULL REFERENCES tasks(id), user_id INTEGER NOT NULL REFERENCES users(id), body TEXT NOT NULL);

INSERT INTO users (id, name, email, role, color) VALUES
  (1, 'Maya Lin', 'maya@kanban.example', 'admin', '#6366f1'), (2, 'Jordan Cruz', 'jordan@kanban.example', 'lead', '#0ea5e9'),
  (3, 'Nadia Kim', 'nadia@kanban.example', 'member', '#f59e0b'), (4, 'Rafael Silva', 'rafael@kanban.example', 'guest', '#8b5cf6');
INSERT INTO columns (id, name, color, most, position, is_done) VALUES
  (1, 'Ready', '#3b82f6', 0, 1, 0), (2, 'In progress', '#f59e0b', 2, 2, 0), (3, 'Review', '#8b5cf6', 3, 3, 0), (4, 'Done', '#10b981', 0, 4, 1);
INSERT INTO tasks (id, column_id, title, about, priority, points, user_id, due, position) VALUES
  (1, 1, 'Double clicks on a filter', 'The second click shouldn''t count.', 'High', 3, 3, date('now', '+2 days'), 1),
  (2, 1, 'Overdue tasks by mail', 'Each morning, to the leads.', 'Medium', 3, NULL, '', 2),
  (3, 2, 'Drag cards between columns', 'With the mouse, and with arrows.', 'High', 8, 2, date('now', '-1 days'), 1),
  (4, 3, 'Tasks as a list', '', 'Low', 2, 3, '', 1),
  (5, 4, 'Comments', '', 'Medium', 5, 2, date('now', '-9 days'), 1);
INSERT INTO comments (task_id, user_id, body) VALUES (3, 1, 'Works well with the mouse. What about the keyboard?'), (3, 2, 'There are arrows on each card.');

-- down
DROP TABLE comments;
DROP TABLE tasks;
DROP TABLE columns;
DROP TABLE users;
