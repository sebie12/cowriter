"""allow longer project titles and instructions

Revision ID: d15eed25d98c
Revises: 1219311cc0e3
Create Date: 2026-12-07 22:21:21.009811

"""
from alembic import op
import sqlalchemy as sa


# revision identifiers, used by Alembic.
revision = 'd15eed25d98c'
down_revision = '1219311cc0e3'
branch_labels = None
depends_on = None

NAMING_CONVENTION = {
    "uq": "uq_%(table_name)s_%(column_0_name)s",
}


def _set_sqlite_foreign_keys(enabled):
    # SQLite rebuilds the table for these changes; with foreign keys on, dropping the old
    # projects table would cascade-delete every project's chats, documents and memories.
    if op.get_bind().dialect.name != "sqlite":
        return

    value = "ON" if enabled else "OFF"
    with op.get_context().autocommit_block():
        op.execute(f"PRAGMA foreign_keys={value}")


def _check_sqlite_foreign_keys():
    if op.get_bind().dialect.name != "sqlite":
        return

    violation = op.get_bind().execute(sa.text("PRAGMA foreign_key_check")).first()
    if violation:
        raise RuntimeError(f"Foreign key violation after migration: {violation}")


def upgrade():
    _set_sqlite_foreign_keys(False)
    with op.batch_alter_table("projects", naming_convention=NAMING_CONVENTION) as batch_op:
        batch_op.alter_column('name',
               existing_type=sa.VARCHAR(length=100),
               type_=sa.String(length=200),
               existing_nullable=False)
        batch_op.alter_column('description',
               existing_type=sa.VARCHAR(length=255),
               type_=sa.Text(),
               existing_nullable=True)
    _set_sqlite_foreign_keys(True)
    _check_sqlite_foreign_keys()


def downgrade():
    _set_sqlite_foreign_keys(False)
    with op.batch_alter_table("projects", naming_convention=NAMING_CONVENTION) as batch_op:
        batch_op.alter_column('description',
               existing_type=sa.Text(),
               type_=sa.VARCHAR(length=255),
               existing_nullable=True)
        batch_op.alter_column('name',
               existing_type=sa.String(length=200),
               type_=sa.VARCHAR(length=100),
               existing_nullable=False)
    _set_sqlite_foreign_keys(True)
    _check_sqlite_foreign_keys()
