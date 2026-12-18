-- ============================================================================
-- CLIENIX v1.0.3 (C++ Edition) - PostgreSQL 17 / 18 Full Schema Script
-- يبني قاعدة البيانات الكاملة المتوافقة 100% مع برنامج CLIENIX (15 جدولًا + الفهارس)
-- غيّر كلمة المرور 'CLIENIX_StrongPass_2026' إلى كلمة مرور قوية من اختيارك قبل التنفيذ
--
-- طريقة التشغيل الموصى بها (عبر psql بأمر واحد):
--   psql -U postgres -f setup_postgres.sql
--
-- إذا كنت تستخدم pgAdmin (Query Tool):
--   1) نفّذ [الجزء الأول] فقط وأنت متصل بقاعدة postgres
--   2) ثم افتح Query Tool جديدًا على قاعدة clienix ونفّذ [الجزء الثاني] بدون سطر \c clienix
-- ============================================================================

-- ========================= [الجزء الأول: على قاعدة postgres] =========================

DO $$
BEGIN
    IF NOT EXISTS (SELECT FROM pg_catalog.pg_roles WHERE rolname = 'clienix_app') THEN
        CREATE ROLE clienix_app WITH LOGIN PASSWORD 'CLIENIX_StrongPass_2026';
    END IF;
END
$$;

CREATE DATABASE clienix
    WITH OWNER = clienix_app
         ENCODING = 'UTF8'
         TEMPLATE = template0;

GRANT ALL PRIVILEGES ON DATABASE clienix TO clienix_app;

-- ========================= [الجزء الثاني: داخل قاعدة clienix] =========================
\c clienix

ALTER SCHEMA public OWNER TO clienix_app;
GRANT ALL PRIVILEGES ON SCHEMA public TO clienix_app;

SET ROLE clienix_app;

-- 1. جدول المستخدمين والصلاحيات والصور الشخصية
CREATE TABLE IF NOT EXISTS users (
    id SERIAL PRIMARY KEY,
    username TEXT UNIQUE NOT NULL,
    password_hash TEXT NOT NULL,
    role TEXT DEFAULT 'admin',
    can_add INTEGER NOT NULL DEFAULT 1,
    can_edit INTEGER NOT NULL DEFAULT 1,
    can_delete INTEGER NOT NULL DEFAULT 1,
    can_upload INTEGER NOT NULL DEFAULT 1,
    client_scope TEXT NOT NULL DEFAULT 'all',
    is_active INTEGER NOT NULL DEFAULT 1,
    can_view_phone INTEGER NOT NULL DEFAULT 1,
    can_view_national_id INTEGER NOT NULL DEFAULT 1,
    can_view_tax_number INTEGER NOT NULL DEFAULT 1,
    can_view_commercial_register INTEGER NOT NULL DEFAULT 1,
    can_view_address INTEGER NOT NULL DEFAULT 1,
    can_view_tax_office INTEGER NOT NULL DEFAULT 1,
    can_view_portals INTEGER NOT NULL DEFAULT 1,
    can_view_reports INTEGER NOT NULL DEFAULT 1,
    avatar_b64 TEXT NOT NULL DEFAULT ''
);

-- 2. جدول العملاء والبيانات الضريبية والترتيب والأرشفة
CREATE TABLE IF NOT EXISTS clients (
    id SERIAL PRIMARY KEY,
    client_name TEXT NOT NULL,
    file_number TEXT NOT NULL,
    file_sub TEXT NOT NULL DEFAULT '',
    tax_number TEXT NOT NULL,
    commercial_register TEXT NOT NULL DEFAULT '',
    national_id TEXT NOT NULL DEFAULT '',
    activity TEXT NOT NULL DEFAULT '',
    phone TEXT NOT NULL DEFAULT '',
    contact_person TEXT NOT NULL DEFAULT '',
    address TEXT NOT NULL DEFAULT '',
    tax_office TEXT NOT NULL DEFAULT '',
    legal_entity TEXT NOT NULL DEFAULT '',
    notes TEXT NOT NULL DEFAULT '',
    archived INTEGER NOT NULL DEFAULT 0,
    is_vat INTEGER NOT NULL DEFAULT 0,
    is_withholding INTEGER NOT NULL DEFAULT 0,
    display_order INTEGER NOT NULL DEFAULT 0,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 3. جدول أرقام الملفات المتعددة للعميل (الأساسي والفرعي والمخفي)
CREATE TABLE IF NOT EXISTS client_files (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    file_number TEXT NOT NULL,
    file_sub TEXT NOT NULL DEFAULT '',
    label TEXT NOT NULL DEFAULT '',
    is_hidden INTEGER NOT NULL DEFAULT 0,
    is_primary INTEGER NOT NULL DEFAULT 0,
    sort_order INTEGER NOT NULL DEFAULT 0,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 4. جدول شجرة المجلدات والمجلدات الفرعية للعملاء
CREATE TABLE IF NOT EXISTS folders (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    parent_id INTEGER REFERENCES folders (id) ON DELETE CASCADE,
    file_id INTEGER,
    folder_name TEXT NOT NULL,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);
CREATE UNIQUE INDEX IF NOT EXISTS idx_folders_unique
    ON folders (client_id, COALESCE(file_id, 0), COALESCE(parent_id, 0), folder_name);

-- 5. جدول المستندات والمرفقات وسنة المستند وسلة المهملات
CREATE TABLE IF NOT EXISTS documents (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    doc_title TEXT NOT NULL,
    doc_year TEXT NOT NULL,
    doc_date TEXT NOT NULL DEFAULT '',
    file_path TEXT NOT NULL,
    uploaded_at TEXT DEFAULT CURRENT_TIMESTAMP,
    folder_id INTEGER REFERENCES folders (id) ON DELETE SET NULL,
    is_deleted INTEGER NOT NULL DEFAULT 0,
    deleted_at TEXT NOT NULL DEFAULT '',
    deleted_ts BIGINT NOT NULL DEFAULT 0,
    deleted_by TEXT NOT NULL DEFAULT ''
);

-- 6. جدول فهرس البحث النصي داخل المستندات
CREATE TABLE IF NOT EXISTS document_text_index (
    doc_id INTEGER PRIMARY KEY REFERENCES documents (id) ON DELETE CASCADE,
    file_mtime DOUBLE PRECISION NOT NULL DEFAULT 0,
    file_size INTEGER NOT NULL DEFAULT 0,
    file_ext TEXT NOT NULL DEFAULT '',
    normalized_text TEXT NOT NULL DEFAULT '',
    raw_text TEXT NOT NULL DEFAULT '',
    indexed_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 7. جدول بيانات دخول البوابات الإلكترونية
CREATE TABLE IF NOT EXISTS client_portals (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    portal_key TEXT NOT NULL,
    portal_user TEXT NOT NULL DEFAULT '',
    portal_password TEXT NOT NULL DEFAULT '',
    gmail_email TEXT NOT NULL DEFAULT '',
    gmail_password TEXT NOT NULL DEFAULT '',
    notes TEXT NOT NULL DEFAULT '',
    updated_at TEXT DEFAULT CURRENT_TIMESTAMP,
    UNIQUE (client_id, portal_key)
);

-- 8. جدول التنبيهات والاستحقاقات والمواعيد
CREATE TABLE IF NOT EXISTS reminders (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    title TEXT NOT NULL,
    due_date TEXT NOT NULL,
    done INTEGER NOT NULL DEFAULT 0,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 9. جدول ربط المستخدمين المقيدين بعملائهم فقط
CREATE TABLE IF NOT EXISTS user_clients (
    user_id INTEGER NOT NULL REFERENCES users (id) ON DELETE CASCADE,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    PRIMARY KEY (user_id, client_id)
);

-- 9-b. صلاحيات المستخدم الإلزامية على مستوى الملف (رئيسي/فرعي) داخل العميل الواحد
-- لا يرى المستخدم المقيد إلا الملفات المسجّلة صراحةً له في هذا الجدول.
CREATE TABLE IF NOT EXISTS user_client_files (
    user_id INTEGER NOT NULL REFERENCES users (id) ON DELETE CASCADE,
    file_id INTEGER NOT NULL REFERENCES client_files (id) ON DELETE CASCADE,
    PRIMARY KEY (user_id, file_id)
);

-- 10. جدول تعريف الحقول المخصصة للعملاء
CREATE TABLE IF NOT EXISTS custom_client_fields (
    id SERIAL PRIMARY KEY,
    field_key TEXT UNIQUE NOT NULL,
    label TEXT NOT NULL,
    sort_order INTEGER NOT NULL DEFAULT 0,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 11. جدول قيم الحقول المخصصة لكل عميل
CREATE TABLE IF NOT EXISTS client_custom_values (
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    field_key TEXT NOT NULL,
    field_value TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (client_id, field_key)
);

-- 12. جدول سجل النشاط والمراجعة
CREATE TABLE IF NOT EXISTS audit_log (
    id SERIAL PRIMARY KEY,
    ts TEXT NOT NULL,
    username TEXT NOT NULL,
    action TEXT NOT NULL,
    details TEXT NOT NULL DEFAULT ''
);

-- 13. جدول مزامنة التغييرات اللحظية بين أجهزة المكتب
CREATE TABLE IF NOT EXISTS sync_meta (
    id INTEGER PRIMARY KEY CHECK (id = 1),
    version INTEGER NOT NULL DEFAULT 1,
    updated_at TEXT DEFAULT CURRENT_TIMESTAMP
);
INSERT INTO sync_meta (id, version) VALUES (1, 1) ON CONFLICT (id) DO NOTHING;

-- 14. جدول متابعة حالة اتصال المستخدمين المباشرة
CREATE TABLE IF NOT EXISTS user_presence (
    username TEXT PRIMARY KEY,
    is_online INTEGER NOT NULL DEFAULT 0,
    last_seen_ts DOUBLE PRECISION NOT NULL DEFAULT 0,
    device_name TEXT NOT NULL DEFAULT '',
    updated_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- 15. جدول تقارير العميل (الضرائب، السجل التجاري، الغرفة التجارية، التأمينات، الحصر)
CREATE TABLE IF NOT EXISTS client_reports (
    id SERIAL PRIMARY KEY,
    client_id INTEGER NOT NULL REFERENCES clients (id) ON DELETE CASCADE,
    category TEXT NOT NULL,
    report_title TEXT NOT NULL DEFAULT '',
    report_body TEXT NOT NULL,
    created_by TEXT NOT NULL,
    created_at TEXT NOT NULL,
    updated_by TEXT NOT NULL DEFAULT '',
    updated_at TEXT NOT NULL DEFAULT ''
);

ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_phone INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_national_id INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_tax_number INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_commercial_register INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_address INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_tax_office INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_portals INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_reports INTEGER NOT NULL DEFAULT 1;
ALTER TABLE users ADD COLUMN IF NOT EXISTS email TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS address TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS national_id TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS tax_office TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS legal_entity TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS whatsapp_number TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ADD COLUMN IF NOT EXISTS contact_email TEXT NOT NULL DEFAULT '';
ALTER TABLE clients ALTER COLUMN commercial_register SET DEFAULT '';
ALTER TABLE documents ADD COLUMN IF NOT EXISTS doc_date TEXT NOT NULL DEFAULT '';
ALTER TABLE documents ADD COLUMN IF NOT EXISTS is_deleted INTEGER NOT NULL DEFAULT 0;
ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_at TEXT NOT NULL DEFAULT '';
ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_ts BIGINT NOT NULL DEFAULT 0;
ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_by TEXT NOT NULL DEFAULT '';
ALTER TABLE clients DROP CONSTRAINT IF EXISTS clients_file_number_file_sub_key;
ALTER TABLE client_files DROP CONSTRAINT IF EXISTS client_files_file_number_file_sub_key;

DO $$
BEGIN
    IF EXISTS (
        SELECT 1 FROM pg_attribute
        WHERE attrelid = to_regclass('user_client_files')
          AND attname = 'client_id'
          AND NOT attisdropped
    ) THEN
        UPDATE user_client_files ucf
        SET client_id = cf.client_id
        FROM client_files cf
        WHERE cf.id = ucf.file_id
          AND ucf.client_id IS NULL;
        BEGIN
            ALTER TABLE user_client_files ALTER COLUMN client_id DROP NOT NULL;
        EXCEPTION WHEN OTHERS THEN
            NULL;
        END;
    END IF;
END $$;

CREATE INDEX IF NOT EXISTS idx_clients_tax_number ON clients (tax_number);
CREATE INDEX IF NOT EXISTS idx_clients_file_number ON clients (file_number, file_sub);
CREATE INDEX IF NOT EXISTS idx_documents_client_folder ON documents (client_id, folder_id);
CREATE INDEX IF NOT EXISTS idx_documents_deleted ON documents (is_deleted, deleted_ts);
CREATE INDEX IF NOT EXISTS idx_documents_client_active ON documents (client_id, is_deleted);
CREATE INDEX IF NOT EXISTS idx_documents_year ON documents (doc_year);
CREATE INDEX IF NOT EXISTS idx_folders_client_parent ON folders (client_id, parent_id);
CREATE INDEX IF NOT EXISTS idx_client_files_cid ON client_files (client_id);
CREATE INDEX IF NOT EXISTS idx_reminders_due ON reminders (client_id, done, due_date);
CREATE INDEX IF NOT EXISTS idx_audit_username ON audit_log (username);
CREATE INDEX IF NOT EXISTS idx_client_reports_cid ON client_reports (client_id, category);
CREATE INDEX IF NOT EXISTS idx_ucf_user ON user_client_files (user_id);
CREATE INDEX IF NOT EXISTS idx_ucf_file ON user_client_files (file_id);

RESET ROLE;

GRANT ALL PRIVILEGES ON ALL TABLES IN SCHEMA public TO clienix_app;
GRANT ALL PRIVILEGES ON ALL SEQUENCES IN SCHEMA public TO clienix_app;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT ALL ON TABLES TO clienix_app;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT ALL ON SEQUENCES TO clienix_app;
